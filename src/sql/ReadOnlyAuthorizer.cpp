#include "sql/ReadOnlyAuthorizer.h"

#include "core/util/Text.h"

#include <sqlite3.h>

#include <array>

namespace ousia::sql {

namespace {

// Built-in functions that must stay unavailable even though the authorizer
// whitelists SQLITE_FUNCTION in general (doc 06 section 5). The file I/O and
// internal-table functions do not exist in this build; denying them anyway
// keeps the sandbox intact if the compile flags ever change.
constexpr std::array<std::string_view, 11> kDeniedFunctions{{
    "load_extension",
    "randomblob",
    "zeroblob",
    "sqlite_compileoption_get",
    "sqlite_compileoption_used",
    "sqlite_offset",
    "readfile",
    "writefile",
    "sqlite_dbdata",
    "sqlite_dbpage",
    "sqlite_stmt",
}};

// Reads of internal schema tables (sqlite_master, sqlite_temp_master, ...)
// leak file structure and are part of the file-reading surface we deny.
bool isInternalTable(const char* table)
{
    if (table == nullptr) {
        return false;
    }
    const std::string_view name(table);
    return name.size() >= 7 && core::iequalsAscii(name.substr(0, 7), "sqlite_");
}

struct ActionName {
    int code;
    std::string_view name;
};

// Readable names for the action codes a user statement can trigger; used in
// the "仅支持只读查询：禁止 …" error message.
constexpr std::array<ActionName, 27> kActionNames{{
    {SQLITE_CREATE_INDEX, "CREATE INDEX"},
    {SQLITE_CREATE_TABLE, "CREATE TABLE"},
    {SQLITE_CREATE_TEMP_INDEX, "CREATE TEMP INDEX"},
    {SQLITE_CREATE_TEMP_TABLE, "CREATE TEMP TABLE"},
    {SQLITE_CREATE_TEMP_TRIGGER, "CREATE TEMP TRIGGER"},
    {SQLITE_CREATE_TEMP_VIEW, "CREATE TEMP VIEW"},
    {SQLITE_CREATE_TRIGGER, "CREATE TRIGGER"},
    {SQLITE_CREATE_VIEW, "CREATE VIEW"},
    {SQLITE_DELETE, "DELETE"},
    {SQLITE_DROP_INDEX, "DROP INDEX"},
    {SQLITE_DROP_TABLE, "DROP TABLE"},
    {SQLITE_DROP_TEMP_INDEX, "DROP TEMP INDEX"},
    {SQLITE_DROP_TEMP_TABLE, "DROP TEMP TABLE"},
    {SQLITE_DROP_TEMP_TRIGGER, "DROP TEMP TRIGGER"},
    {SQLITE_DROP_TEMP_VIEW, "DROP TEMP VIEW"},
    {SQLITE_DROP_TRIGGER, "DROP TRIGGER"},
    {SQLITE_DROP_VIEW, "DROP VIEW"},
    {SQLITE_INSERT, "INSERT"},
    {SQLITE_TRANSACTION, "TRANSACTION"},
    {SQLITE_UPDATE, "UPDATE"},
    {SQLITE_ATTACH, "ATTACH DATABASE"},
    {SQLITE_DETACH, "DETACH DATABASE"},
    {SQLITE_ALTER_TABLE, "ALTER TABLE"},
    {SQLITE_REINDEX, "REINDEX"},
    {SQLITE_ANALYZE, "ANALYZE"},
    {SQLITE_CREATE_VTABLE, "CREATE VIRTUAL TABLE"},
    {SQLITE_DROP_VTABLE, "DROP VIRTUAL TABLE"},
}};

} // namespace

ReadOnlyAuthorizer::~ReadOnlyAuthorizer() = default;

bool ReadOnlyAuthorizer::isDeniedFunction(std::string_view name)
{
    for (const std::string_view denied : kDeniedFunctions) {
        if (core::iequalsAscii(denied, name)) {
            return true;
        }
    }
    return false;
}

std::string_view ReadOnlyAuthorizer::deniedFunctionIn(std::string_view message)
{
    for (const std::string_view denied : kDeniedFunctions) {
        // The ASCII-insensitive scan keeps the check cheap and correct for
        // "no such function: LOAD_EXTENSION" style messages.
        std::size_t position = 0;
        while ((position = message.find(denied.front(), position)) != std::string_view::npos) {
            if (core::iequalsAscii(message.substr(position, denied.size()), denied)) {
                return denied;
            }
            ++position;
        }
    }
    return {};
}

void ReadOnlyAuthorizer::install(sqlite3* db)
{
    if (db == nullptr) {
        return;
    }
    db_ = db;
    sqlite3_set_authorizer(db, &ReadOnlyAuthorizer::authThunk, this);
}

void ReadOnlyAuthorizer::uninstall()
{
    if (db_ != nullptr) {
        sqlite3_set_authorizer(db_, nullptr, nullptr);
        db_ = nullptr;
    }
}

void ReadOnlyAuthorizer::addGridTable(std::string_view vtableName, core::EntityId gridId)
{
    if (!vtableName.empty()) {
        gridTables_[std::string(vtableName)] = gridId;
    }
}

void ReadOnlyAuthorizer::clearGridTables()
{
    gridTables_.clear();
}

void ReadOnlyAuthorizer::beginRun()
{
    sourceGrids_.clear();
    seenGrids_.clear();
    denial_.clear();
}

int ReadOnlyAuthorizer::authThunk(void* userData, int actionCode, const char* arg1, const char* arg2,
    const char* /*dbName*/, const char* /*triggerOrViewName*/)
{
    return static_cast<ReadOnlyAuthorizer*>(userData)->authorize(actionCode, arg1, arg2);
}

int ReadOnlyAuthorizer::authorize(int actionCode, const char* arg1, const char* arg2)
{
    switch (actionCode) {
    case SQLITE_SELECT:
    case SQLITE_RECURSIVE: return SQLITE_OK;

    case SQLITE_READ: {
        // Reads of our virtual tables double as dependency discovery; reads
        // of anything else (recursive CTEs, internal schema tables) carry no
        // grid. Internal tables additionally hit the file-reading deny rule.
        if (isInternalTable(arg1)) {
            denial_ = std::string("读取内部表 ") + (arg1 != nullptr ? arg1 : "");
            return SQLITE_DENY;
        }
        if (arg1 != nullptr) {
            const auto it = gridTables_.find(arg1);
            if (it != gridTables_.end() && seenGrids_.insert(it->second).second) {
                sourceGrids_.push_back(it->second);
            }
        }
        return SQLITE_OK;
    }

    case SQLITE_FUNCTION: {
        // arg2 carries the function name; arg1 stays NULL per the API.
        if ((arg2 != nullptr && isDeniedFunction(arg2)) || (arg1 != nullptr && isDeniedFunction(arg1))) {
            denial_ = std::string("函数 ") + (arg2 != nullptr ? arg2 : (arg1 != nullptr ? arg1 : "?"));
            return SQLITE_DENY;
        }
        return SQLITE_OK;
    }

    case SQLITE_PRAGMA: {
        denial_ = std::string("PRAGMA ") + (arg1 != nullptr ? arg1 : "");
        return SQLITE_DENY;
    }

    default: {
        for (const ActionName& action : kActionNames) {
            if (action.code == actionCode) {
                denial_ = std::string(action.name);
                return SQLITE_DENY;
            }
        }
        denial_ = "操作 " + std::to_string(actionCode);
        return SQLITE_DENY;
    }
    }
}

} // namespace ousia::sql
