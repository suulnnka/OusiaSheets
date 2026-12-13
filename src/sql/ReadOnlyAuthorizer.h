#pragma once

#include "core/types/EntityId.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct sqlite3;

namespace ousia::sql {

// Strict read-only whitelist for the SQL sandbox (doc 06 section 5).
//
// Installed on the private :memory: connection before any user statement is
// prepared. Only SELECT / READ / RECURSIVE and harmless built-in functions
// are allowed; everything else is denied at prepare time and reported with a
// readable action name ("INSERT", "PRAGMA user_version", ...). The SQLITE_READ
// callbacks double as dependency discovery (doc 06 section 4): reads of
// registered virtual table names are mapped back to their grid ids, reads of
// anything unknown (recursive CTEs, temp bookkeeping) are allowed but ignored.
class ReadOnlyAuthorizer {
public:
    ReadOnlyAuthorizer() = default;
    ~ReadOnlyAuthorizer();

    ReadOnlyAuthorizer(const ReadOnlyAuthorizer&) = delete;
    ReadOnlyAuthorizer& operator=(const ReadOnlyAuthorizer&) = delete;

    // Installs / removes the sqlite3 authorizer callback on *db*. Internal
    // schema statements (CREATE VIRTUAL TABLE) must run while uninstalled.
    void install(sqlite3* db);
    void uninstall();
    bool installed() const { return db_ != nullptr; }

    // Registers a virtual table name (normal or $visible form) together with
    // the grid it projects, so SQLITE_READ callbacks become dependencies.
    void addGridTable(std::string_view vtableName, core::EntityId gridId);
    void clearGridTables();

    // Drops the dependency and denial state of the previous statement.
    void beginRun();

    // Grids read by the statement prepared since beginRun(), de-duplicated,
    // in first-read order.
    const std::vector<core::EntityId>& sourceGrids() const { return sourceGrids_; }

    // Readable name of the most recently denied action ("INSERT",
    // "PRAGMA user_version", "函数 randomblob"); empty when nothing was denied.
    const std::string& denial() const { return denial_; }

    // True for the functions denied even under SQLITE_FUNCTION
    // ("load_extension", "randomblob", "readfile", ...).
    static bool isDeniedFunction(std::string_view name);

    // First denied-function name that appears in *message* ("no such
    // function: load_extension"), or empty when none matches.
    static std::string_view deniedFunctionIn(std::string_view message);

private:
    int authorize(int actionCode, const char* arg1, const char* arg2);
    static int authThunk(void* userData, int actionCode, const char* arg1, const char* arg2,
        const char* dbName, const char* triggerOrViewName);

    sqlite3* db_ = nullptr;
    std::unordered_map<std::string, core::EntityId> gridTables_;
    std::vector<core::EntityId> sourceGrids_;
    std::unordered_set<core::EntityId> seenGrids_;
    std::string denial_;
};

} // namespace ousia::sql
