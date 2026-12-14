#include "sql/OusiaVTabModule.h"

#include "sql/SqlQueryEngine.h"

#include "core/model/Table.h"
#include "core/types/CellValue.h"
#include "core/types/ErrorCode.h"
#include "core/util/Clock.h"
#include "core/util/ColumnLabel.h"

#include <sqlite3.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <optional>

namespace ousia::sql {

namespace {

// Index-plan flags communicated from xBestIndex to xFilter.
constexpr int kIdxSeek = 1;    // rowid = ? constraint mapped to argv[0]
constexpr int kIdxOrdered = 2; // ORDER BY rowid ASC: scan order already matches

// ------------------------------------------------------------------------------------------
// SQL text helpers
// ------------------------------------------------------------------------------------------

std::string quoteSqlText(std::string_view text)
{
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('\'');
    for (const char c : text) {
        if (c == '\'') {
            out.push_back('\'');
        }
        out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

// ------------------------------------------------------------------------------------------
// Cell value -> SQLite value mapping (doc 06 section 3.1)
// ------------------------------------------------------------------------------------------

// Integral doubles become INTEGER when exactly representable in int64.
std::optional<sqlite3_int64> integralInt64(double value)
{
    if (!std::isfinite(value) || std::trunc(value) != value) {
        return std::nullopt;
    }
    if (value < -9223372036854775808.0 || value >= 9223372036854775808.0) {
        return std::nullopt;
    }
    return static_cast<sqlite3_int64>(value);
}

// "YYYY-MM-DD HH:MM:SS" in UTC; the time part is omitted at exactly midnight.
void resultDateTime(sqlite3_context* ctx, double unixMs)
{
    if (!std::isfinite(unixMs)) {
        sqlite3_result_null(ctx);
        return;
    }
    const auto ms = static_cast<std::int64_t>(std::llround(unixMs));
    const core::CivilTime time = core::civilFromUnixMs(ms, 0);
    char buffer[48];
    if (time.hour == 0 && time.minute == 0 && time.second == 0 && time.millisecond == 0) {
        std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d", time.year, time.month, time.day);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d", time.year, time.month, time.day,
            time.hour, time.minute, time.second);
    }
    sqlite3_result_text(ctx, buffer, -1, SQLITE_TRANSIENT);
}

void resultCellValue(sqlite3_context* ctx, const core::CellValue& value, const core::Grid* grid,
    OusiaVTabRunState* runState, int rowPos, int colPos)
{
    switch (value.type()) {
    case core::CellValueType::Empty:
    case core::CellValueType::Computed: sqlite3_result_null(ctx); break;

    case core::CellValueType::Number: {
        const double number = value.number();
        if (const std::optional<sqlite3_int64> integral = integralInt64(number)) {
            sqlite3_result_int64(ctx, *integral);
        } else {
            sqlite3_result_double(ctx, number);
        }
        break;
    }

    case core::CellValueType::Boolean: sqlite3_result_int64(ctx, value.boolean() ? 1 : 0); break;

    case core::CellValueType::DateTime: resultDateTime(ctx, value.number()); break;

    case core::CellValueType::Duration: sqlite3_result_double(ctx, value.number()); break;

    case core::CellValueType::String:
    case core::CellValueType::Json: {
        // The grid owns the text and cannot change while the statement runs
        // (single thread, document pinned): hand it over without a copy.
        const std::string& text = value.text();
        sqlite3_result_text(ctx, text.data(), static_cast<int>(text.size()), SQLITE_STATIC);
        break;
    }

    case core::CellValueType::Error:
        if (runState != nullptr) {
            noteCellError(*runState, grid, rowPos, colPos);
        }
        sqlite3_result_null(ctx);
        break;
    }
}

// ------------------------------------------------------------------------------------------
// Virtual table and cursor state
// ------------------------------------------------------------------------------------------

struct OusiaGridVtab {
    sqlite3_vtab base;
    const core::Grid* grid = nullptr;
    const core::Table* table = nullptr; // grid as Table when it is one (filtered-out rows)
    bool visibleOnly = false;
    OusiaVTabRunState* runState = nullptr;
    std::vector<OusiaVTabColumn> columns;
};

struct OusiaGridCursor {
    sqlite3_vtab_cursor base;
    const OusiaGridVtab* vtab = nullptr;
    int rowPos = 0; // grid row position the cursor points at
};

int bodyStart(const OusiaGridVtab& vtab)
{
    return vtab.grid->headerRows();
}

int bodyEnd(const OusiaGridVtab& vtab)
{
    return vtab.grid->rowCount() - vtab.grid->footerRows();
}

bool rowVisible(const OusiaGridVtab& vtab, int rowPos)
{
    if (vtab.grid->isRowHidden(rowPos)) {
        return false;
    }
    if (vtab.table != nullptr && vtab.table->rows[static_cast<std::size_t>(rowPos)].filteredOut) {
        return false;
    }
    return true;
}

void advanceWhileInvisible(const OusiaGridVtab& vtab, int& rowPos)
{
    const int end = bodyEnd(vtab);
    while (rowPos < end && !rowVisible(vtab, rowPos)) {
        ++rowPos;
    }
}

// ------------------------------------------------------------------------------------------
// Module callbacks
// ------------------------------------------------------------------------------------------

// Module arguments arrive as the raw text of each CREATE VIRTUAL TABLE
// argument expression; a single-quoted literal keeps its quotes.
std::string unquoteText(const char* text)
{
    if (text == nullptr) {
        return {};
    }
    std::string_view view(text);
    if (view.size() >= 2 && view.front() == '\'' && view.back() == '\'') {
        view = view.substr(1, view.size() - 2);
        std::string out;
        out.reserve(view.size());
        for (std::size_t i = 0; i < view.size(); ++i) {
            out.push_back(view[i]);
            if (view[i] == '\'' && i + 1 < view.size() && view[i + 1] == '\'') {
                ++i; // doubled quote
            }
        }
        return out;
    }
    return std::string(view);
}

int ousiaGridConnect(sqlite3* db, void* /*aux*/, int argc, const char* const* argv, sqlite3_vtab** ppVtab,
    char** pzErr)
{
    // argv[0..2] are the module name, the database name and the table name;
    // the projection state follows from argv[3] on (doc: standard vtab args).
    if (argc < 6 || argv[3] == nullptr || argv[4] == nullptr || argv[5] == nullptr) {
        *pzErr = sqlite3_mprintf("ousia_grid: missing module arguments");
        return SQLITE_ERROR;
    }

    auto* vtab = new (std::nothrow) OusiaGridVtab();
    if (vtab == nullptr) {
        return SQLITE_NOMEM;
    }
    const std::string gridArg = unquoteText(argv[3]);
    const std::string runStateArg = unquoteText(argv[5]);
    vtab->grid = reinterpret_cast<const core::Grid*>(std::strtoull(gridArg.c_str(), nullptr, 10));
    vtab->visibleOnly = std::strchr(argv[4], '1') != nullptr;
    vtab->runState = reinterpret_cast<OusiaVTabRunState*>(std::strtoull(runStateArg.c_str(), nullptr, 10));
    vtab->table = dynamic_cast<const core::Table*>(vtab->grid);

    // Remaining arguments come in name/colPos pairs.
    const bool wellFormed = (argc - 6) % 2 == 0;
    if (wellFormed) {
        vtab->columns.reserve(static_cast<std::size_t>((argc - 6) / 2));
        for (int i = 6; i + 1 < argc; i += 2) {
            OusiaVTabColumn column;
            column.name = unquoteText(argv[i]);
            column.colPos = argv[i + 1] != nullptr ? std::atoi(argv[i + 1]) : 0;
            vtab->columns.push_back(std::move(column));
        }
    }

    // Declared schema: data columns, then the hidden helpers. HIDDEN keeps
    // them out of SELECT * while still allowing explicit references.
    std::string declaration = "CREATE TABLE x(";
    for (std::size_t i = 0; i < vtab->columns.size(); ++i) {
        if (i != 0) {
            declaration += ", ";
        }
        declaration += quoteSqlIdentifier(vtab->columns[i].name);
    }
    declaration += ", \"_row_index\" INTEGER HIDDEN";
    for (const OusiaVTabColumn& column : vtab->columns) {
        declaration += ", \"_col_";
        declaration += core::columnLabel(column.colPos);
        declaration += "\" INTEGER HIDDEN";
    }
    declaration += ")";

    const int rc = sqlite3_declare_vtab(db, declaration.c_str());
    if (rc != SQLITE_OK || !wellFormed || vtab->grid == nullptr) {
        delete vtab;
        *pzErr = sqlite3_mprintf("ousia_grid: invalid module arguments");
        return SQLITE_ERROR;
    }
    *ppVtab = &vtab->base;
    return SQLITE_OK;
}

int ousiaGridDisconnect(sqlite3_vtab* vtabBase)
{
    delete reinterpret_cast<OusiaGridVtab*>(vtabBase);
    return SQLITE_OK;
}

int ousiaGridBestIndex(sqlite3_vtab* vtabBase, sqlite3_index_info* info)
{
    auto* vtab = reinterpret_cast<OusiaGridVtab*>(vtabBase);
    const sqlite3_int64 rows = std::max(1, bodyEnd(*vtab) - bodyStart(*vtab));

    // A rowid equality constraint becomes a direct position seek; SQLite
    // expands rowid IN (...) into one such seek per element. The constraint
    // stays in the WHERE clause (omit = 0) so SQLite re-checks the value
    // with its own comparison semantics.
    int seekConstraint = -1;
    for (int i = 0; i < info->nConstraint; ++i) {
        const auto& constraint = info->aConstraint[i];
        if (constraint.usable && constraint.iColumn == -1 && constraint.op == SQLITE_INDEX_CONSTRAINT_EQ) {
            seekConstraint = i;
            break;
        }
    }

    int idxNum = 0;
    if (seekConstraint >= 0) {
        info->aConstraintUsage[seekConstraint].argvIndex = 1;
        idxNum |= kIdxSeek;
    }

    // The body scan yields rows in ascending rowid order, so ORDER BY rowid
    // needs no sorter.
    if (info->nOrderBy > 0) {
        bool ascendingRowid = true;
        for (int i = 0; i < info->nOrderBy; ++i) {
            if (info->aOrderBy[i].iColumn != -1 || info->aOrderBy[i].desc != 0) {
                ascendingRowid = false;
                break;
            }
        }
        if (ascendingRowid) {
            idxNum |= kIdxOrdered;
            info->orderByConsumed = true;
        }
    }

    const bool seekUsed = (idxNum & kIdxSeek) != 0;
    info->idxNum = idxNum;
    info->estimatedCost = seekUsed ? 1.0 : static_cast<double>(rows);
    info->estimatedRows = seekUsed ? 1 : rows;
    return SQLITE_OK;
}

int ousiaGridOpen(sqlite3_vtab* vtabBase, sqlite3_vtab_cursor** ppCursor)
{
    auto* cursor = new (std::nothrow) OusiaGridCursor();
    if (cursor == nullptr) {
        return SQLITE_NOMEM;
    }
    cursor->vtab = reinterpret_cast<OusiaGridVtab*>(vtabBase);
    *ppCursor = &cursor->base;
    return SQLITE_OK;
}

int ousiaGridClose(sqlite3_vtab_cursor* cursorBase)
{
    delete reinterpret_cast<OusiaGridCursor*>(cursorBase);
    return SQLITE_OK;
}

// Rowid of a seek constraint argument; 0 (= "no such row") for anything that
// does not denote an integral number.
sqlite3_int64 seekRowid(sqlite3_value* value)
{
    switch (sqlite3_value_type(value)) {
    case SQLITE_INTEGER: return sqlite3_value_int64(value);
    case SQLITE_FLOAT: {
        if (const std::optional<sqlite3_int64> integral = integralInt64(sqlite3_value_double(value))) {
            return *integral;
        }
        return 0;
    }
    case SQLITE_TEXT: {
        const char* text = reinterpret_cast<const char*>(sqlite3_value_text(value));
        if (text == nullptr) {
            return 0;
        }
        char* end = nullptr;
        const long long parsed = std::strtoll(text, &end, 10);
        return end != nullptr && *end == '\0' && end != text ? static_cast<sqlite3_int64>(parsed) : 0;
    }
    default: return 0;
    }
}

int ousiaGridFilter(sqlite3_vtab_cursor* cursorBase, int idxNum, const char* /*idxStr*/, int argc,
    sqlite3_value** argv)
{
    auto* cursor = reinterpret_cast<OusiaGridCursor*>(cursorBase);
    const OusiaGridVtab& vtab = *cursor->vtab;
    const core::Grid& grid = *vtab.grid;

    if ((idxNum & kIdxSeek) != 0 && argc > 0) {
        const sqlite3_int64 rowid = seekRowid(argv[0]);
        // rowid is the row's number — the header row is 0 and the data rows
        // are counted from 1 — hence the grid position itself; only body rows
        // exist in the table, everything else seeks to EOF.
        if (rowid >= 1 && rowid <= grid.rowCount()) {
            const int pos = static_cast<int>(rowid);
            const bool inBody = pos >= bodyStart(vtab) && pos < bodyEnd(vtab)
                && (!vtab.visibleOnly || rowVisible(vtab, pos));
            cursor->rowPos = inBody ? pos : bodyEnd(vtab);
            return SQLITE_OK;
        }
        cursor->rowPos = bodyEnd(vtab);
        return SQLITE_OK;
    }

    cursor->rowPos = bodyStart(vtab);
    if (vtab.visibleOnly) {
        advanceWhileInvisible(vtab, cursor->rowPos);
    }
    return SQLITE_OK;
}

int ousiaGridNext(sqlite3_vtab_cursor* cursorBase)
{
    auto* cursor = reinterpret_cast<OusiaGridCursor*>(cursorBase);
    ++cursor->rowPos;
    if (cursor->vtab->visibleOnly) {
        advanceWhileInvisible(*cursor->vtab, cursor->rowPos);
    }
    return SQLITE_OK;
}

int ousiaGridEof(sqlite3_vtab_cursor* cursorBase)
{
    auto* cursor = reinterpret_cast<OusiaGridCursor*>(cursorBase);
    return cursor->rowPos >= bodyEnd(*cursor->vtab) ? 1 : 0;
}

int ousiaGridColumn(sqlite3_vtab_cursor* cursorBase, sqlite3_context* ctx, int columnId)
{
    auto* cursor = reinterpret_cast<OusiaGridCursor*>(cursorBase);
    const OusiaGridVtab& vtab = *cursor->vtab;
    const int dataCount = static_cast<int>(vtab.columns.size());

    if (columnId == dataCount) {
        // _row_index: the row's number in the grid (the header row is 0).
        sqlite3_result_int64(ctx, cursor->rowPos);
        return SQLITE_OK;
    }
    if (columnId > dataCount) {
        // _col_<letter>: stable positional alias for the data column.
        const OusiaVTabColumn& column = vtab.columns[static_cast<std::size_t>(columnId - dataCount - 1)];
        resultCellValue(ctx, vtab.grid->valueAt(cursor->rowPos, column.colPos), vtab.grid, vtab.runState,
            cursor->rowPos, column.colPos);
        return SQLITE_OK;
    }
    if (columnId < 0) {
        sqlite3_result_null(ctx);
        return SQLITE_OK;
    }
    const OusiaVTabColumn& column = vtab.columns[static_cast<std::size_t>(columnId)];
    resultCellValue(ctx, vtab.grid->valueAt(cursor->rowPos, column.colPos), vtab.grid, vtab.runState,
        cursor->rowPos, column.colPos);
    return SQLITE_OK;
}

int ousiaGridRowid(sqlite3_vtab_cursor* cursorBase, sqlite3_int64* pRowid)
{
    auto* cursor = reinterpret_cast<OusiaGridCursor*>(cursorBase);
    // The row's number in the grid, which is what a rowid = ? seek takes.
    *pRowid = cursor->rowPos;
    return SQLITE_OK;
}

const sqlite3_module* ousiaGridModule()
{
    static const sqlite3_module module = [] {
        sqlite3_module value = {};
        value.iVersion = 1;
        // xCreate == xConnect: all state lives in the document, creating a
        // table is just connecting to it. xUpdate stays NULL: read-only.
        value.xCreate = ousiaGridConnect;
        value.xConnect = ousiaGridConnect;
        value.xBestIndex = ousiaGridBestIndex;
        value.xDisconnect = ousiaGridDisconnect;
        value.xDestroy = ousiaGridDisconnect;
        value.xOpen = ousiaGridOpen;
        value.xClose = ousiaGridClose;
        value.xFilter = ousiaGridFilter;
        value.xNext = ousiaGridNext;
        value.xEof = ousiaGridEof;
        value.xColumn = ousiaGridColumn;
        value.xRowid = ousiaGridRowid;
        return value;
    }();
    return &module;
}

} // namespace

std::string quoteSqlIdentifier(std::string_view name)
{
    std::string out;
    out.reserve(name.size() + 2);
    out.push_back('"');
    for (const char c : name) {
        if (c == '"') {
            out.push_back('"');
        }
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

bool OusiaVTabModule::registerModule(sqlite3* db)
{
    return sqlite3_create_module(db, "ousia_grid", ousiaGridModule(), nullptr) == SQLITE_OK;
}

std::string OusiaVTabModule::createSql(std::string_view tableName, const Descriptor& descriptor)
{
    std::string sql = "CREATE VIRTUAL TABLE temp.";
    sql += quoteSqlIdentifier(tableName);
    sql += " USING ousia_grid(";
    sql += quoteSqlText(std::to_string(reinterpret_cast<std::uintptr_t>(descriptor.grid)));
    sql += ", ";
    sql += descriptor.visibleOnly ? "'1'" : "'0'";
    sql += ", ";
    sql += quoteSqlText(std::to_string(reinterpret_cast<std::uintptr_t>(descriptor.runState)));
    for (const OusiaVTabColumn& column : descriptor.columns) {
        sql += ", ";
        sql += quoteSqlText(column.name);
        sql += ", ";
        sql += std::to_string(column.colPos);
    }
    sql += ")";
    return sql;
}

void noteCellError(OusiaVTabRunState& state, const core::Grid* grid, int rowPos, int colPos)
{
    const auto cellKey = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(rowPos)) << 32)
        | static_cast<std::uint32_t>(colPos);
    if (!state.reportedErrorCells.emplace(grid->id(), cellKey).second) {
        return; // one warning line per cell and statement, not per scan
    }
    const std::string tableName = state.document != nullptr
        ? SqlQueryEngine::qualifiedName(*state.document, grid->id())
        : grid->name();
    std::string message = "单元格 " + tableName + "::" + core::columnLabel(colPos)
        + std::to_string(rowPos + 1) + " 的公式结果为错误 ("
        + std::string(core::errorLabel(grid->valueAt(rowPos, colPos).errorCode()))
        + ")，已按 NULL 处理";
    state.warnings.push_back(std::move(message));
}

} // namespace ousia::sql
