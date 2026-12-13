#include "sql/SqlQueryEngine.h"

#include "sql/OusiaVTabModule.h"
#include "sql/ReadOnlyAuthorizer.h"

#include "core/model/QueryTable.h"
#include "core/model/Sheet.h"
#include "core/types/CellValue.h"
#include "core/util/ColumnLabel.h"
#include "core/util/Text.h"

#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ousia::sql {

namespace {

// ------------------------------------------------------------------------------------------
// Small text helpers
// ------------------------------------------------------------------------------------------

bool isSpaceByte(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

bool contains(std::string_view haystack, std::string_view needle)
{
    return haystack.find(needle) != std::string_view::npos;
}

// True when everything after the first statement is whitespace, stray
// semicolons or comments (so the input was really a single statement).
bool isTrailingBlank(const char* tail)
{
    const char* p = tail;
    for (;;) {
        while (*p != '\0' && isSpaceByte(*p)) {
            ++p;
        }
        if (*p == '\0') {
            return true;
        }
        if (*p == ';') {
            ++p;
            continue;
        }
        if (p[0] == '-' && p[1] == '-') {
            p += 2;
            while (*p != '\0' && *p != '\n') {
                ++p;
            }
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p != '\0' && !(p[0] == '*' && p[1] == '/')) {
                ++p;
            }
            if (*p != '\0') {
                p += 2;
            }
            continue;
        }
        return false;
    }
}

// First bare SQL keyword of the statement (upper-cased ASCII), skipping
// whitespace and comments. "" when the input does not start with one.
std::string firstKeyword(std::string_view sql)
{
    std::size_t i = 0;
    for (;;) {
        while (i < sql.size() && isSpaceByte(sql[i])) {
            ++i;
        }
        if (i + 1 < sql.size() && sql[i] == '-' && sql[i + 1] == '-') {
            i += 2;
            while (i < sql.size() && sql[i] != '\n') {
                ++i;
            }
            continue;
        }
        if (i + 1 < sql.size() && sql[i] == '/' && sql[i + 1] == '*') {
            i += 2;
            while (i + 1 < sql.size() && !(sql[i] == '*' && sql[i + 1] == '/')) {
                ++i;
            }
            i = std::min(i + 2, sql.size());
            continue;
        }
        break;
    }
    if (i >= sql.size()) {
        return {};
    }
    const auto startsIdentifier = [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return std::isalpha(u) != 0 || u == '_';
    };
    const auto continuesIdentifier = [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return std::isalnum(u) != 0 || u == '_';
    };
    if (!startsIdentifier(sql[i])) {
        return {};
    }
    std::string word;
    while (i < sql.size() && continuesIdentifier(sql[i])) {
        const char c = sql[i];
        word.push_back(c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c);
        ++i;
    }
    return word;
}

// ------------------------------------------------------------------------------------------
// Error classification (doc 06 section 5)
// ------------------------------------------------------------------------------------------

std::string forbiddenMessage(const std::string& denial)
{
    if (denial.empty()) {
        return "仅支持只读查询（写入、DDL、PRAGMA、ATTACH 均不可用）";
    }
    return "仅支持只读查询：禁止 " + denial + "（写入、DDL、PRAGMA、ATTACH 均不可用）";
}

// Write attempts SQLite rejects against virtual tables before the authorizer
// sees an action code; they are still forbidden writes.
bool isVirtualWriteReject(std::string_view message)
{
    static constexpr std::array<std::string_view, 4> kMarkers{{
        "virtual tables may not be indexed",
        "virtual tables may not be altered",
        "cannot create triggers on virtual tables",
        "may not be modified",
    }};
    for (const std::string_view marker : kMarkers) {
        if (contains(message, marker)) {
            return true;
        }
    }
    return false;
}

SqlError classifyError(int resultCode, const std::string& sqliteMessage, const ReadOnlyAuthorizer& authorizer)
{
    SqlError error;
    if (!authorizer.denial().empty()) {
        error.kind = SqlErrorKind::ForbiddenWrite;
        error.message = forbiddenMessage(authorizer.denial());
        return error;
    }
    if (resultCode == SQLITE_AUTH || contains(sqliteMessage, "not authorized") || isVirtualWriteReject(sqliteMessage)) {
        error.kind = SqlErrorKind::ForbiddenWrite;
        error.message = forbiddenMessage({});
        return error;
    }
    if (const std::string_view denied = ReadOnlyAuthorizer::deniedFunctionIn(sqliteMessage); !denied.empty()) {
        // load_extension is compiled out, so it fails as "no such function"
        // instead of reaching the authorizer; still report it as a denial.
        error.kind = SqlErrorKind::ForbiddenWrite;
        error.message = forbiddenMessage("函数 " + std::string(denied));
        return error;
    }
    if (contains(sqliteMessage, "no such table") || contains(sqliteMessage, "no such column")) {
        error.kind = SqlErrorKind::NoSuchTable;
        error.message = sqliteMessage;
        return error;
    }
    // Everything else that fails to compile or run is presented as a syntax
    // problem, with the SQLite text preserved for the workbench.
    error.kind = SqlErrorKind::Syntax;
    error.message = sqliteMessage;
    return error;
}

// ------------------------------------------------------------------------------------------
// Schema assembly (doc 06 section 3.1)
// ------------------------------------------------------------------------------------------

// Same rule as the value mapping: an integral double becomes INTEGER only
// when it is exactly representable in int64.
bool isRepresentableInt64(double value)
{
    if (!std::isfinite(value) || std::trunc(value) != value) {
        return false;
    }
    return value >= -9223372036854775808.0 && value < 9223372036854775808.0;
}

// SQL-visible columns of a grid: the text of the last header row, the column
// letter for empty headers, numeric suffixes for duplicates, and the hidden
// helper names reserved so header text can never shadow them.
std::vector<OusiaVTabColumn> buildColumns(const core::Grid& grid)
{
    std::vector<OusiaVTabColumn> columns;
    columns.reserve(static_cast<std::size_t>(grid.colCount()));
    std::unordered_set<std::string> taken;
    taken.insert("_row_index");
    for (int c = 0; c < grid.colCount(); ++c) {
        taken.insert("_col_" + core::columnLabel(c));
    }
    const bool hasHeader = grid.headerRows() >= 1;
    for (int c = 0; c < grid.colCount(); ++c) {
        std::string name;
        if (hasHeader) {
            const core::CellValue& header = grid.valueAt(grid.headerRows() - 1, c);
            if (!header.isEmpty()) {
                name = header.type() == core::CellValueType::String ? header.text() : header.toPlainString();
            }
        }
        if (name.empty()) {
            name = core::columnLabel(c);
        }
        std::string candidate = name;
        for (int suffix = 2; taken.contains(candidate); ++suffix) {
            candidate = name + "_" + std::to_string(suffix);
        }
        taken.insert(candidate);
        OusiaVTabColumn column;
        column.name = std::move(candidate);
        column.colPos = c;
        columns.push_back(std::move(column));
    }
    return columns;
}

// "INTEGER" | "REAL" | "TEXT" | "BLANK" inferred from the body cells; TEXT is
// the widest kind, so the scan stops widening once a column reads as text.
std::vector<std::string> inferColumnTypes(const core::Grid& grid, const std::vector<OusiaVTabColumn>& columns)
{
    std::vector<std::string> types;
    types.reserve(columns.size());
    const int begin = grid.firstBodyRow();
    const int end = grid.rowCount() - grid.footerRows();
    for (const OusiaVTabColumn& column : columns) {
        bool anyInteger = false;
        bool anyReal = false;
        bool anyText = false;
        for (int row = begin; row < end && !anyText; ++row) {
            switch (grid.valueAt(row, column.colPos).type()) {
            case core::CellValueType::Empty:
            case core::CellValueType::Computed:
            case core::CellValueType::Error: break;
            case core::CellValueType::Boolean: anyInteger = true; break;
            case core::CellValueType::Number: {
                const double number = grid.valueAt(row, column.colPos).number();
                if (isRepresentableInt64(number)) {
                    anyInteger = true;
                } else {
                    anyReal = true;
                }
                break;
            }
            case core::CellValueType::DateTime: anyText = true; break;
            case core::CellValueType::Duration: anyReal = true; break;
            case core::CellValueType::String:
            case core::CellValueType::Json: anyText = true; break;
            }
        }
        if (anyText) {
            types.emplace_back("TEXT");
        } else if (anyInteger && anyReal) {
            types.emplace_back("REAL"); // mixed numerics widen to REAL
        } else if (anyInteger) {
            types.emplace_back("INTEGER");
        } else if (anyReal) {
            types.emplace_back("REAL");
        } else {
            types.emplace_back("BLANK");
        }
    }
    return types;
}

// ------------------------------------------------------------------------------------------
// Result collection
// ------------------------------------------------------------------------------------------

void collectRow(sqlite3_stmt* statement, int columnCount, QueryOutput& output)
{
    std::vector<core::CellValue> row;
    row.reserve(static_cast<std::size_t>(columnCount));
    for (int i = 0; i < columnCount; ++i) {
        switch (sqlite3_column_type(statement, i)) {
        case SQLITE_INTEGER:
            row.push_back(core::CellValue::number(static_cast<double>(sqlite3_column_int64(statement, i))));
            break;
        case SQLITE_FLOAT:
            row.push_back(core::CellValue::number(sqlite3_column_double(statement, i)));
            break;
        case SQLITE_TEXT: {
            const char* text = reinterpret_cast<const char*>(sqlite3_column_text(statement, i));
            const int bytes = sqlite3_column_bytes(statement, i);
            row.push_back(core::CellValue::text(
                text != nullptr ? std::string(text, static_cast<std::size_t>(bytes)) : std::string()));
            break;
        }
        case SQLITE_BLOB: {
            const auto* blob = static_cast<const char*>(sqlite3_column_blob(statement, i));
            const int bytes = sqlite3_column_bytes(statement, i);
            row.push_back(core::CellValue::text(
                blob != nullptr ? std::string(blob, static_cast<std::size_t>(bytes)) : std::string()));
            break;
        }
        default: row.emplace_back(); break; // NULL -> Empty
        }
    }
    output.rows.push_back(std::move(row));
}

// ------------------------------------------------------------------------------------------
// Test hook storage
// ------------------------------------------------------------------------------------------

std::atomic<int>& lastCloseResultSlot()
{
    static std::atomic<int> slot{SQLITE_OK};
    return slot;
}

} // namespace

// ------------------------------------------------------------------------------------------
// SqlQueryEngine::Impl
// ------------------------------------------------------------------------------------------

struct SqlQueryEngine::Impl {
    explicit Impl(SqlQueryEngine* engine);
    ~Impl();

    // sqlite3_exec wrapper for internal statements (authorizer uninstalled).
    bool execDdl(const std::string& sql, std::string& error);
    bool dropRegisteredTables(std::string& error);
    static int progressThunk(void* userData);

    SqlQueryEngine* owner = nullptr;
    sqlite3* db = nullptr;
    ReadOnlyAuthorizer authorizer;
    OusiaVTabRunState runState;
    std::vector<std::string> createdTables; // registered virtual table names
    std::function<bool()> cancelChecker;
    std::chrono::steady_clock::time_point runStarted{};
    bool timeoutHit = false;
    bool cancelHit = false;
};

SqlQueryEngine::Impl::Impl(SqlQueryEngine* engine)
    : owner(engine)
{
    if (sqlite3_open_v2(":memory:", &db,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_MEMORY, nullptr)
        != SQLITE_OK) {
        if (db != nullptr) {
            sqlite3_close(db);
            db = nullptr;
        }
        return;
    }
    // Defense in depth: the extension loader is compiled out, disable the
    // runtime switch too; keep temp tables in RAM; bound the database to
    // 64 MiB of pages so runaway sorts stay inside the quota (doc 06 section
    // 5). These pragmas run before the authorizer is ever installed.
    (void)sqlite3_db_config(db, SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, 0, static_cast<int*>(nullptr));
    std::string ignored;
    (void)execDdl("PRAGMA temp_store = MEMORY;", ignored);
    (void)execDdl("PRAGMA max_page_count = 16384;", ignored);
    (void)OusiaVTabModule::registerModule(db);
}

SqlQueryEngine::Impl::~Impl()
{
    authorizer.uninstall();
    if (db != nullptr) {
        sqlite3_progress_handler(db, 0, nullptr, nullptr);
        // SQLITE_OK here proves that every statement, cursor and virtual
        // table was released; anything else is a leak bug.
        const int closeResult = sqlite3_close(db);
        lastCloseResultSlot().store(closeResult, std::memory_order_relaxed);
        db = nullptr;
    }
}

bool SqlQueryEngine::Impl::execDdl(const std::string& sql, std::string& error)
{
    if (db == nullptr) {
        error = "数据库未打开";
        return false;
    }
    char* message = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &message);
    if (rc != SQLITE_OK) {
        error = message != nullptr ? message : sqlite3_errmsg(db);
        sqlite3_free(message);
        return false;
    }
    return true;
}

bool SqlQueryEngine::Impl::dropRegisteredTables(std::string& error)
{
    bool ok = true;
    for (auto it = createdTables.rbegin(); it != createdTables.rend(); ++it) {
        if (!execDdl("DROP TABLE IF EXISTS temp." + quoteSqlIdentifier(*it), error)) {
            ok = false;
            break;
        }
    }
    createdTables.clear();
    return ok;
}

int SqlQueryEngine::Impl::progressThunk(void* userData)
{
    auto* impl = static_cast<SqlQueryEngine::Impl*>(userData);
    if (impl->owner != nullptr && impl->owner->settings_.timeoutMs > 0) {
        const double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - impl->runStarted)
                              .count();
        if (ms > static_cast<double>(impl->owner->settings_.timeoutMs)) {
            impl->timeoutHit = true;
            return 1; // SQLITE_INTERRUPT
        }
    }
    if (impl->cancelChecker && impl->cancelChecker()) {
        impl->cancelHit = true;
        return 1;
    }
    return 0;
}

// ------------------------------------------------------------------------------------------
// SqlQueryEngine
// ------------------------------------------------------------------------------------------

std::string_view sqlErrorLabel(SqlErrorKind kind)
{
    switch (kind) {
    case SqlErrorKind::None: return {};
    case SqlErrorKind::Syntax: return "语法错误";
    case SqlErrorKind::ForbiddenWrite: return "仅支持只读查询";
    case SqlErrorKind::NoSuchTable: return "表或列不存在";
    case SqlErrorKind::Cycle: return "#SQL_CYCLE!";
    case SqlErrorKind::Timeout: return "查询超时";
    case SqlErrorKind::RowLimit: return "结果已截断";
    }
    return {};
}

core::QueryResult QueryOutput::toQueryResult() const
{
    core::QueryResult result;
    result.columns = columns;
    result.rows = rows;
    return result;
}

SqlQueryEngine::SqlQueryEngine(SqlEngineSettings settings)
    : impl_(new Impl(this))
    , settings_(settings)
{
}

SqlQueryEngine::~SqlQueryEngine()
{
    delete impl_;
}

void SqlQueryEngine::setCancelChecker(std::function<bool()> checker)
{
    impl_->cancelChecker = std::move(checker);
}

int SqlQueryEngine::lastCloseResult()
{
    return lastCloseResultSlot().load(std::memory_order_relaxed);
}

std::string SqlQueryEngine::qualifiedName(const core::DocumentModel& document, core::EntityId gridId)
{
    const core::Grid* grid = document.gridById(gridId);
    if (grid == nullptr) {
        return {};
    }
    const core::Sheet* sheet = document.sheetOfObject(gridId);
    if (sheet == nullptr || sheet->name.empty()) {
        return grid->name();
    }
    return sheet->name + "::" + grid->name();
}

core::Status SqlQueryEngine::refreshSchema(const core::DocumentModel& document)
{
    Impl& impl = *impl_;
    // Internal CREATE/DROP VIRTUAL TABLE statements must run with the
    // read-only authorizer uninstalled.
    impl.authorizer.uninstall();
    impl.authorizer.clearGridTables();

    std::string error;
    if (!impl.dropRegisteredTables(error)) {
        return core::Status::failure("SQL 查询引擎刷新失败", error);
    }

    impl.runState.document = &document;
    impl.runState.warnings.clear();
    impl.runState.reportedErrorCells.clear();

    const std::vector<core::Grid*> grids = document.grids();

    // The short form is registered only when unique across every grid of the
    // document (doc 06 section 3.1).
    std::unordered_map<std::string, int> shortNameCounts;
    for (const core::Grid* grid : grids) {
        ++shortNameCounts[core::toLowerAscii(grid->name())];
    }

    struct Entry {
        core::Grid* grid = nullptr;
        std::string sheetName;
        std::string qualifiedName;
        std::vector<OusiaVTabColumn> columns;
    };
    std::vector<Entry> entries;
    entries.reserve(grids.size());

    for (core::Grid* grid : grids) {
        if (grid->colCount() <= 0) {
            continue; // nothing to project
        }
        const core::QueryTable* queryTable
            = grid->isQueryTable() ? document.queryTableById(grid->id()) : nullptr;
        if (queryTable != nullptr && (!queryTable->lastError.empty() || queryTable->result.empty())) {
            continue; // query tables participate only with a successful, non-empty run
        }
        Entry entry;
        entry.grid = grid;
        if (const core::Sheet* sheet = document.sheetOfObject(grid->id()); sheet != nullptr) {
            entry.sheetName = sheet->name;
        }
        entry.qualifiedName = entry.sheetName.empty() ? grid->name() : entry.sheetName + "::" + grid->name();
        entry.columns = buildColumns(*grid);
        entries.push_back(std::move(entry));
    }

    std::unordered_set<std::string> usedNames;
    std::vector<TableInfo> tableInfos;
    tableInfos.reserve(entries.size());

    for (const Entry& entry : entries) {
        const auto countIt = shortNameCounts.find(core::toLowerAscii(entry.grid->name()));
        const bool shortUsable = countIt != shortNameCounts.end() && countIt->second == 1;

        // Registration order: qualified, short, then the $visible variants.
        std::vector<std::pair<std::string, bool>> names;
        names.emplace_back(entry.qualifiedName, false);
        if (shortUsable) {
            names.emplace_back(entry.grid->name(), false);
        }
        names.emplace_back(entry.qualifiedName + "$visible", true);
        if (shortUsable) {
            names.emplace_back(entry.grid->name() + "$visible", true);
        }

        for (const auto& [name, visibleOnly] : names) {
            if (!usedNames.insert(name).second) {
                continue; // a "$visible" variant collided with a real table name
            }
            OusiaVTabModule::Descriptor descriptor;
            descriptor.grid = entry.grid;
            descriptor.visibleOnly = visibleOnly;
            descriptor.runState = &impl.runState;
            descriptor.columns = entry.columns;
            if (!impl.execDdl(OusiaVTabModule::createSql(name, descriptor), error)) {
                return core::Status::failure("SQL 查询引擎刷新失败", error);
            }
            impl.createdTables.push_back(name);
            impl.authorizer.addGridTable(name, entry.grid->id());
        }

        TableInfo info;
        info.name = entry.grid->name();
        info.qualifiedName = entry.qualifiedName;
        info.sheetName = entry.sheetName;
        info.gridId = entry.grid->id();
        info.isQueryTable = entry.grid->isQueryTable();
        for (const OusiaVTabColumn& column : entry.columns) {
            info.columns.push_back(column.name);
        }
        info.columnTypes = inferColumnTypes(*entry.grid, entry.columns);
        info.rowCount = entry.grid->bodyRowCount();
        tableInfos.push_back(std::move(info));
    }

    std::sort(tableInfos.begin(), tableInfos.end(), [](const TableInfo& a, const TableInfo& b) {
        return std::tie(a.name, a.qualifiedName) < std::tie(b.name, b.qualifiedName);
    });
    tables_ = std::move(tableInfos);

    // User statements from now on run behind the read-only whitelist.
    impl.authorizer.install(impl.db);
    return core::Status::success();
}

SqlRun SqlQueryEngine::run(std::string_view sql)
{
    SqlRun result;
    QueryOutput& output = result.output;
    Impl& impl = *impl_;

    // Per-run state resets first: warnings, dependencies, denial memory.
    impl.authorizer.beginRun();
    impl.runState.warnings.clear();
    impl.runState.reportedErrorCells.clear();
    impl.timeoutHit = false;
    impl.cancelHit = false;
    if (impl.db == nullptr) {
        result.error.kind = SqlErrorKind::Syntax;
        result.error.message = "数据库未打开";
        return result;
    }
    if (!impl.authorizer.installed()) {
        impl.authorizer.install(impl.db);
    }

    // VACUUM has no authorizer action code and would silently rebuild the
    // empty main database: reject it by keyword before preparing.
    if (firstKeyword(sql) == "VACUUM") {
        result.error.kind = SqlErrorKind::ForbiddenWrite;
        result.error.message = forbiddenMessage("VACUUM");
        return result;
    }

    const auto started = std::chrono::steady_clock::now();
    impl.runStarted = started;
    sqlite3_progress_handler(impl.db, 1000, &Impl::progressThunk, &impl);

    sqlite3_stmt* statement = nullptr;
    const char* tail = nullptr;
    const int prepareRc
        = sqlite3_prepare_v2(impl.db, sql.data(), static_cast<int>(sql.size()), &statement, &tail);
    {
        struct StatementGuard {
            sqlite3_stmt* handle;
            ~StatementGuard()
            {
                if (handle != nullptr) {
                    sqlite3_finalize(handle);
                }
            }
        } guard{statement};

        if (prepareRc == SQLITE_OK && statement == nullptr) {
            result.error.kind = SqlErrorKind::Syntax;
            result.error.message = "语句为空";
        } else if (prepareRc != SQLITE_OK) {
            result.error = classifyError(prepareRc, sqlite3_errmsg(impl.db), impl.authorizer);
        } else if (tail != nullptr && !isTrailingBlank(tail)) {
            result.error.kind = SqlErrorKind::Syntax;
            result.error.message = "一次只能执行一条语句：第一条语句之后还有多余输入";
        } else {
            const int columnCount = sqlite3_column_count(statement);
            output.columns.reserve(static_cast<std::size_t>(columnCount));
            for (int i = 0; i < columnCount; ++i) {
                const char* name = sqlite3_column_name(statement, i);
                output.columns.emplace_back(name != nullptr ? name : "");
            }
            const int maxRows = impl.owner != nullptr ? impl.owner->settings_.maxRows : 0;
            const int timeoutMs = impl.owner != nullptr ? impl.owner->settings_.timeoutMs : 0;
            for (;;) {
                const int stepRc = sqlite3_step(statement);
                if (stepRc == SQLITE_ROW) {
                    if (maxRows > 0 && static_cast<int>(output.rows.size()) >= maxRows) {
                        output.truncated = true; // one extra row confirmed more exist; not returned
                        break;
                    }
                    collectRow(statement, columnCount, output);
                    continue;
                }
                if (stepRc == SQLITE_DONE) {
                    break;
                }
                if (stepRc == SQLITE_INTERRUPT || impl.timeoutHit || impl.cancelHit) {
                    result.error.kind = SqlErrorKind::Timeout;
                    result.error.message = impl.cancelHit
                        ? std::string("查询已取消")
                        : "查询超时（上限 " + std::to_string(timeoutMs) + " ms），已中断";
                } else {
                    result.error = classifyError(stepRc, sqlite3_errmsg(impl.db), impl.authorizer);
                }
                break;
            }
        }
    }
    sqlite3_progress_handler(impl.db, 1000, nullptr, nullptr);

    output.warnings = std::move(impl.runState.warnings);
    output.sourceGrids = impl.authorizer.sourceGrids();
    output.elapsedMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started)
                           .count();
    return result;
}

} // namespace ousia::sql
