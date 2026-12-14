#pragma once

#include "core/model/Document.h"
#include "core/util/Status.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

namespace ousia::sql {

// doc 06 section 5.
enum class SqlErrorKind : std::uint8_t {
    None = 0,
    Syntax,          // SQL_SYNTAX
    ForbiddenWrite,  // SQL_FORBIDDEN_WRITE
    NoSuchTable,     // SQL_NO_SUCH_TABLE
    Cycle,           // SQL_CYCLE
    Timeout,         // SQL_TIMEOUT
    RowLimit,        // SQL_ROW_LIMIT
};

// Display labels: "语法错误", "仅支持只读查询", ...
std::string_view sqlErrorLabel(SqlErrorKind kind);

struct SqlError {
    SqlErrorKind kind = SqlErrorKind::None;
    std::string message;

    bool ok() const { return kind == SqlErrorKind::None; }
};

// One executed statement.
struct QueryOutput {
    std::vector<std::string> columns;
    // Values mapped per doc 06 section 3.1 (NULL, INTEGER/FLOAT, TEXT).
    std::vector<std::vector<core::CellValue>> rows;
    // True when more than maxRows rows matched; rows holds the first maxRows.
    bool truncated = false;
    double elapsedMs = 0.0;
    // Grids whose data the statement reads; the caller uses them for
    // dependency tracking and #SQL_CYCLE! detection. Empty for statements
    // that touch no table.
    std::vector<core::EntityId> sourceGrids;
    // One line per error cell whose value was mapped to NULL while producing
    // rows ("单元格 … 的公式结果为错误 …"), de-duplicated per cell.
    std::vector<std::string> warnings;

    core::QueryResult toQueryResult() const;
};

struct SqlRun {
    QueryOutput output;
    SqlError error;

    bool ok() const { return error.ok(); }
};

struct SqlEngineSettings {
    int timeoutMs = 3000;
    int maxRows = 50000;
};

// What the schema browser shows for one registered table.
struct TableInfo {
    std::string name;          // short table name
    std::string qualifiedName; // "Sheet::Table"
    std::string sheetName;
    core::EntityId gridId = core::kInvalidId;
    bool isQueryTable = false;
    std::vector<std::string> columns;
    // "INTEGER" | "REAL" | "TEXT" | "BLANK", inferred from the body cells.
    std::vector<std::string> columnTypes;
    int rowCount = 0;
};

// Isolated read-only SQL runtime (doc 06): a private :memory: SQLite
// connection whose tables are virtual-table projections of the document's
// grids. The document is never opened by user SQL.
//
// The engine is not thread-safe and belongs to one thread. The document it
// was refreshed against must stay alive and must not change its structure
// until the next refreshSchema(); cell values are read live.
class SqlQueryEngine {
public:
    explicit SqlQueryEngine(SqlEngineSettings settings = {});
    ~SqlQueryEngine();

    SqlQueryEngine(const SqlQueryEngine&) = delete;
    SqlQueryEngine& operator=(const SqlQueryEngine&) = delete;

    const SqlEngineSettings& settings() const { return settings_; }
    void setSettings(const SqlEngineSettings& settings) { settings_ = settings; }

    // (Re)creates the virtual tables for every table and query table of the
    // document and enables the read-only authorizer afterwards:
    //   * "Sheet::Table" is always registered;
    //   * the short name "Table" is registered when it is unique in the document;
    //   * "Table$visible" exposes only rows that are neither hidden nor filtered out;
    //   * body rows only (header and footer rows excluded); the hidden column
    //     _row_index carries the row's number (the header row is 0), which is
    //     also the rowid;
    //   * query tables take part only with a successful, non-empty result.
    core::Status refreshSchema(const core::DocumentModel& document);

    // Registered tables of the last refreshSchema(), sorted by name.
    const std::vector<TableInfo>& tables() const { return tables_; }

    // Runs one read-only statement against the registered schema.
    SqlRun run(std::string_view sql);

    // Polled together with the timeout check; returning true aborts the
    // running statement with SqlErrorKind::Timeout.
    void setCancelChecker(std::function<bool()> checker);

    // Test hook: the sqlite3_close() result of the engine destroyed last.
    // SQLITE_OK proves that no statement, cursor or virtual table leaked.
    static int lastCloseResult();

    // "Sheet::Table" for a grid of the document, or "Table" without a sheet.
    static std::string qualifiedName(const core::DocumentModel& document, core::EntityId gridId);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    SqlEngineSettings settings_;
    std::vector<TableInfo> tables_;
};

} // namespace ousia::sql
