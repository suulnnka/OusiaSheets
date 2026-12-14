#include "storage/SchemaMigrator.h"

#include "core/model/Table.h"

#include <sqlite3.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ousia::storage {

namespace {

// The schema DDL (doc 03 section 4), verbatim: every CHECK constraint,
// default and index is part of the file format. The versions differ in what
// a table's bands look like and where a formula lives: version 1 kept the
// formula on the cell, version 2 — on the column, with the cell holding
// nothing but the cached result of a formula column's data row; version 3 —
// the current one — gives every table exactly one header row, row 0, whose
// cells live in header_cells apart from the data, and has no header columns.
constexpr std::string_view kSharedDdlHead = R"SQL(
CREATE TABLE document_meta (
    key         TEXT PRIMARY KEY NOT NULL,
    value       TEXT NOT NULL
) WITHOUT ROWID;

CREATE TABLE sheets (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    name        TEXT    NOT NULL UNIQUE,
    order_key   INTEGER NOT NULL,
    bg_color    TEXT    NOT NULL DEFAULT '#F5F5F7',
    show_grid   INTEGER NOT NULL DEFAULT 0,
    zoom        REAL    NOT NULL DEFAULT 1.0,
    scroll_x    REAL    NOT NULL DEFAULT 0.0,
    scroll_y    REAL    NOT NULL DEFAULT 0.0,
    created_at  INTEGER NOT NULL,
    updated_at  INTEGER NOT NULL
);

CREATE INDEX idx_sheets_order ON sheets(order_key);

CREATE TABLE canvas_objects (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    sheet_id     INTEGER NOT NULL REFERENCES sheets(id) ON DELETE CASCADE,
    obj_type     TEXT    NOT NULL CHECK (obj_type IN ('table', 'query_table', 'chart', 'textbox', 'shape', 'image')),
    name         TEXT    NOT NULL,
    x            REAL    NOT NULL DEFAULT 0.0,
    y            REAL    NOT NULL DEFAULT 0.0,
    width        REAL    NOT NULL DEFAULT 300.0,
    height       REAL    NOT NULL DEFAULT 200.0,
    rotation     REAL    NOT NULL DEFAULT 0.0,
    z_index      INTEGER NOT NULL DEFAULT 0,
    locked       INTEGER NOT NULL DEFAULT 0,
    visible      INTEGER NOT NULL DEFAULT 1,
    payload_json TEXT    NOT NULL DEFAULT '{}',
    UNIQUE(sheet_id, name)
);

CREATE INDEX idx_canvas_objects_sheet ON canvas_objects(sheet_id, z_index);

CREATE TABLE cell_styles (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    hash        TEXT    NOT NULL UNIQUE,
    style_json  TEXT    NOT NULL
);

CREATE TABLE cell_formats (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    hash         TEXT    NOT NULL UNIQUE,
    format_kind  TEXT    NOT NULL CHECK (format_kind IN (
        'auto', 'number', 'currency', 'percent', 'date_time',
        'duration', 'text', 'checkbox', 'star_rating', 'slider', 'stepper', 'popup'
    )),
    options_json TEXT    NOT NULL DEFAULT '{}'
);
)SQL";

// The table record up to version 2: header rows and columns were bands of
// variable size.
constexpr std::string_view kV2TableRecord = R"SQL(
CREATE TABLE tables (
    object_id          INTEGER PRIMARY KEY REFERENCES canvas_objects(id) ON DELETE CASCADE,
    header_rows        INTEGER NOT NULL DEFAULT 1 CHECK (header_rows BETWEEN 0 AND 5),
    header_cols        INTEGER NOT NULL DEFAULT 1 CHECK (header_cols BETWEEN 0 AND 5),
    footer_rows        INTEGER NOT NULL DEFAULT 0 CHECK (footer_rows BETWEEN 0 AND 5),
    freeze_header_rows INTEGER NOT NULL DEFAULT 0,
    freeze_header_cols INTEGER NOT NULL DEFAULT 0,
    show_title         INTEGER NOT NULL DEFAULT 1,
    alternating_rows   INTEGER NOT NULL DEFAULT 1,
    default_row_height REAL    NOT NULL DEFAULT 26.0,
    default_col_width  REAL    NOT NULL DEFAULT 108.0,
    theme_json         TEXT    NOT NULL DEFAULT '{}',
    sort_rules_json    TEXT    NOT NULL DEFAULT '[]',
    filter_rules_json  TEXT    NOT NULL DEFAULT '[]'
);
)SQL";

// The table record since version 3: the header row is fixed (row 0), only
// the footer band is still counted.
constexpr std::string_view kV3TableRecord = R"SQL(
CREATE TABLE tables (
    object_id          INTEGER PRIMARY KEY REFERENCES canvas_objects(id) ON DELETE CASCADE,
    -- 标题行固定为第 0 行（单元格在 header_cells 中），这里只有表尾行数
    footer_rows        INTEGER NOT NULL DEFAULT 0 CHECK (footer_rows BETWEEN 0 AND 5),
    freeze_header_rows INTEGER NOT NULL DEFAULT 0,
    show_title         INTEGER NOT NULL DEFAULT 1,
    alternating_rows   INTEGER NOT NULL DEFAULT 1,
    default_row_height REAL    NOT NULL DEFAULT 26.0,
    default_col_width  REAL    NOT NULL DEFAULT 108.0,
    theme_json         TEXT    NOT NULL DEFAULT '{}',
    sort_rules_json    TEXT    NOT NULL DEFAULT '[]',
    filter_rules_json  TEXT    NOT NULL DEFAULT '[]'
);
)SQL";

constexpr std::string_view kSharedDdlRows = R"SQL(
CREATE TABLE table_rows (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    table_id         INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    order_key        INTEGER NOT NULL,
    height           REAL    NOT NULL DEFAULT 26.0,
    hidden           INTEGER NOT NULL DEFAULT 0,
    filtered_out     INTEGER NOT NULL DEFAULT 0,
    default_style_id INTEGER REFERENCES cell_styles(id) ON DELETE SET NULL
);

CREATE INDEX idx_table_rows_order ON table_rows(table_id, order_key);
)SQL";

constexpr std::string_view kV1ColumnsAndCells = R"SQL(
CREATE TABLE table_cols (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    table_id         INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    order_key        INTEGER NOT NULL,
    width            REAL    NOT NULL DEFAULT 108.0,
    hidden           INTEGER NOT NULL DEFAULT 0,
    default_style_id INTEGER REFERENCES cell_styles(id) ON DELETE SET NULL
);

CREATE INDEX idx_table_cols_order ON table_cols(table_id, order_key);

CREATE TABLE cells (
    table_id        INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    row_id          INTEGER NOT NULL REFERENCES table_rows(id)    ON DELETE CASCADE,
    col_id          INTEGER NOT NULL REFERENCES table_cols(id)    ON DELETE CASCADE,

    value_type      INTEGER NOT NULL DEFAULT 0,
    num_value       REAL,
    raw_text        TEXT,

    formula_source  TEXT,
    formula_ir_json TEXT,

    cached_type     INTEGER NOT NULL DEFAULT 0,
    cached_num      REAL,
    cached_text     TEXT,
    error_code      INTEGER NOT NULL DEFAULT 0,
    error_message   TEXT,

    style_id        INTEGER REFERENCES cell_styles(id)  ON DELETE SET NULL,
    format_id       INTEGER REFERENCES cell_formats(id) ON DELETE SET NULL,
    control_json    TEXT,
    updated_at      INTEGER NOT NULL DEFAULT 0,

    PRIMARY KEY (table_id, row_id, col_id)
) WITHOUT ROWID;

CREATE INDEX idx_cells_formula ON cells(table_id) WHERE value_type = 6;
)SQL";

constexpr std::string_view kV2ColumnsAndCells = R"SQL(
CREATE TABLE table_cols (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    table_id         INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    order_key        INTEGER NOT NULL,
    width            REAL    NOT NULL DEFAULT 108.0,
    hidden           INTEGER NOT NULL DEFAULT 0,
    default_style_id INTEGER REFERENCES cell_styles(id) ON DELETE SET NULL,

    -- 列级公式定义与结构化引用 IR（不允许单格公式；NULL 表示普通数据列，非 NULL 表示公式列）
    formula_source   TEXT,            -- 人类可读列公式文本，如 '= (余额$1 ?? 0) + 收入 - 支出'
    formula_ir_json  TEXT             -- 列级结构化引用绑定（保存目标 table_id/row_id/col_id 与 row_delta）
);

CREATE INDEX idx_table_cols_order ON table_cols(table_id, order_key);
-- 便于快速扫描公式列以重建内存 DAG
CREATE INDEX idx_table_cols_formula ON table_cols(table_id) WHERE formula_source IS NOT NULL;

-- value_type / cached_type 枚举:
--   0 = Empty, 1 = Number, 2 = String, 3 = Boolean,
--   4 = DateTime(ms), 5 = Duration(ms), 6 = Computed(公式列数据行缓存), 7 = Error, 8 = JsonObject/Array
-- 说明: 单元格本身不持有公式定义；公式列的数据行仅在此表缓存求值结果（cached_* / error_*）及可选样式覆盖
CREATE TABLE cells (
    table_id        INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    row_id          INTEGER NOT NULL REFERENCES table_rows(id)    ON DELETE CASCADE,
    col_id          INTEGER NOT NULL REFERENCES table_cols(id)    ON DELETE CASCADE,

    value_type      INTEGER NOT NULL DEFAULT 0,
    num_value       REAL,             -- Number / Boolean(0/1) / DateTime / Duration
    raw_text        TEXT,             -- String 原文或用户原始输入文本

    -- 公式列求值结果缓存（打开文档即可立即秒开渲染，无需等待全量重算）
    cached_type     INTEGER NOT NULL DEFAULT 0,
    cached_num      REAL,
    cached_text     TEXT,
    error_code      INTEGER NOT NULL DEFAULT 0,
    error_message   TEXT,

    style_id        INTEGER REFERENCES cell_styles(id)  ON DELETE SET NULL,
    format_id       INTEGER REFERENCES cell_formats(id) ON DELETE SET NULL,
    control_json    TEXT,             -- 单元格级特殊控件覆写（如弹窗当前选项列表）
    updated_at      INTEGER NOT NULL DEFAULT 0,

    PRIMARY KEY (table_id, row_id, col_id)
) WITHOUT ROWID;
)SQL";

// Since version 3: the cells of the header row (row 0), one per column —
// what the column is called, with its style and format. Kept apart from the
// data in cells; a column formula never reads or writes them as data rows.
constexpr std::string_view kV3HeaderCells = R"SQL(
-- 标题行（第 0 行）的单元格：每列一格，与数据分表存放；值列与 cells 的字面值相同
CREATE TABLE header_cells (
    table_id     INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    col_id       INTEGER NOT NULL REFERENCES table_cols(id)    ON DELETE CASCADE,
    value_type   INTEGER NOT NULL DEFAULT 0,   -- 同 cells.value_type，恒为字面值
    num_value    REAL,
    raw_text     TEXT,
    error_code   INTEGER NOT NULL DEFAULT 0,
    error_message TEXT,
    style_id     INTEGER REFERENCES cell_styles(id)  ON DELETE SET NULL,
    format_id    INTEGER REFERENCES cell_formats(id) ON DELETE SET NULL,
    control_json TEXT,
    updated_at   INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY (table_id, col_id)
) WITHOUT ROWID;
)SQL";

constexpr std::string_view kSharedDdlTail = R"SQL(
CREATE TABLE merged_ranges (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    table_id     INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    start_row_id INTEGER NOT NULL REFERENCES table_rows(id)    ON DELETE CASCADE,
    start_col_id INTEGER NOT NULL REFERENCES table_cols(id)    ON DELETE CASCADE,
    end_row_id   INTEGER NOT NULL REFERENCES table_rows(id)    ON DELETE CASCADE,
    end_col_id   INTEGER NOT NULL REFERENCES table_cols(id)    ON DELETE CASCADE
);

CREATE INDEX idx_merged_ranges_table ON merged_ranges(table_id);

CREATE TABLE conditional_rules (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    table_id    INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    scope_json  TEXT    NOT NULL,     -- 作用的行列/区域 ID 列表
    priority    INTEGER NOT NULL DEFAULT 0,
    rule_kind   TEXT    NOT NULL,     -- 'gt'|'lt'|'between'|'contains'|'js_expr'
    rule_expr   TEXT    NOT NULL,
    style_id    INTEGER NOT NULL REFERENCES cell_styles(id) ON DELETE RESTRICT,
    enabled     INTEGER NOT NULL DEFAULT 1
);

CREATE TABLE charts (
    object_id        INTEGER PRIMARY KEY REFERENCES canvas_objects(id) ON DELETE CASCADE,
    chart_type       TEXT NOT NULL CHECK (chart_type IN (
        'bar', 'column', 'stacked_column', 'line', 'area', 'pie', 'donut', 'scatter'
    )),
    title            TEXT NOT NULL DEFAULT '',
    source_spec_json TEXT NOT NULL DEFAULT '{}',
    config_json      TEXT NOT NULL DEFAULT '{}'
);

CREATE TABLE custom_functions (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    name        TEXT    NOT NULL UNIQUE,
    code        TEXT    NOT NULL,
    description TEXT    NOT NULL DEFAULT '',
    enabled     INTEGER NOT NULL DEFAULT 1,
    updated_at  INTEGER NOT NULL
);

CREATE TABLE sql_queries (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    name         TEXT    NOT NULL UNIQUE,
    sql_text     TEXT    NOT NULL,
    description  TEXT    NOT NULL DEFAULT '',
    auto_refresh INTEGER NOT NULL DEFAULT 1,
    updated_at   INTEGER NOT NULL
);

CREATE TABLE query_tables (
    object_id           INTEGER PRIMARY KEY REFERENCES canvas_objects(id) ON DELETE CASCADE,
    query_id            INTEGER REFERENCES sql_queries(id) ON DELETE SET NULL,
    sql_text            TEXT    NOT NULL,
    auto_refresh        INTEGER NOT NULL DEFAULT 1,
    show_title          INTEGER NOT NULL DEFAULT 1,
    alternating_rows    INTEGER NOT NULL DEFAULT 1,
    column_formats_json TEXT    NOT NULL DEFAULT '{}',
    theme_json          TEXT    NOT NULL DEFAULT '{}',
    cached_result_json  TEXT    NOT NULL DEFAULT '{"columns":[],"rows":[]}',
    last_error          TEXT,
    last_run_at         INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE media_assets (
    sha256     TEXT    PRIMARY KEY NOT NULL,
    mime_type  TEXT    NOT NULL,
    byte_size  INTEGER NOT NULL,
    width      INTEGER,
    height     INTEGER,
    data       BLOB    NOT NULL
) WITHOUT ROWID;
)SQL";

const std::string kV1Ddl = std::string(kSharedDdlHead) + std::string(kV2TableRecord) + std::string(kSharedDdlRows)
    + std::string(kV1ColumnsAndCells) + std::string(kSharedDdlTail);
const std::string kV3Ddl = std::string(kSharedDdlHead) + std::string(kV3TableRecord) + std::string(kSharedDdlRows)
    + std::string(kV2ColumnsAndCells) + std::string(kV3HeaderCells) + std::string(kSharedDdlTail);

// External SQL interop view (doc 03 section 6). Version 2 names the column
// the formula of a cell belongs to instead of the formula of the cell.
constexpr std::string_view kV1CellsReadableView = R"SQL(
CREATE VIEW v_cells_readable AS
SELECT
    s.name                              AS sheet_name,
    co.name                             AS table_name,
    r.order_key                         AS row_order,
    c.order_key                         AS col_order,
    ce.value_type,
    COALESCE(ce.cached_text, ce.raw_text, CAST(ce.cached_num AS TEXT), CAST(ce.num_value AS TEXT)) AS display_value,
    ce.formula_source
FROM cells ce
JOIN tables t          ON t.object_id = ce.table_id
JOIN canvas_objects co ON co.id       = t.object_id
JOIN sheets s          ON s.id        = co.sheet_id
JOIN table_rows r      ON r.id        = ce.row_id
JOIN table_cols c      ON c.id        = ce.col_id;
)SQL";

constexpr std::string_view kV2CellsReadableView = R"SQL(
CREATE VIEW v_cells_readable AS
SELECT
    s.name                              AS sheet_name,
    co.name                             AS table_name,
    r.order_key                         AS row_order,
    c.order_key                         AS col_order,
    ce.value_type,
    COALESCE(ce.cached_text, ce.raw_text, CAST(ce.cached_num AS TEXT), CAST(ce.num_value AS TEXT)) AS display_value,
    c.formula_source                    AS col_formula_source
FROM cells ce
JOIN tables t          ON t.object_id = ce.table_id
JOIN canvas_objects co ON co.id       = t.object_id
JOIN sheets s          ON s.id        = co.sheet_id
JOIN table_rows r      ON r.id        = ce.row_id
JOIN table_cols c      ON c.id        = ce.col_id;
)SQL";

// Version 3 also shows the title of a data row's column; the header cells
// themselves are not in cells.
constexpr std::string_view kV3CellsReadableView = R"SQL(
CREATE VIEW v_cells_readable AS
SELECT
    s.name                              AS sheet_name,
    co.name                             AS table_name,
    r.order_key                         AS row_order,
    c.order_key                         AS col_order,
    hc.raw_text                         AS col_title,
    ce.value_type,
    COALESCE(ce.cached_text, ce.raw_text, CAST(ce.cached_num AS TEXT), CAST(ce.num_value AS TEXT)) AS display_value,
    c.formula_source                    AS col_formula_source
FROM cells ce
JOIN tables t          ON t.object_id = ce.table_id
JOIN canvas_objects co ON co.id       = t.object_id
JOIN sheets s          ON s.id        = co.sheet_id
JOIN table_rows r      ON r.id        = ce.row_id
JOIN table_cols c      ON c.id        = ce.col_id
LEFT JOIN header_cells hc ON hc.table_id = ce.table_id AND hc.col_id = ce.col_id;
)SQL";

// Meta keys a migration writes for the application to report once: v1 -> v2
// when it turned single-cell formulas into values; v2 -> v3 always, as a
// small JSON object with the numbers of tables that received a header row and
// of header rows that became data rows.
constexpr std::string_view kConvertedFormulasMeta = "migrated_cell_formulas";
constexpr std::string_view kMigratedHeaderMeta = "migrated_table_header";

void appendLog(std::string* log, const std::string& line)
{
    if (log != nullptr) {
        log->append(line);
        log->push_back('\n');
    }
}

// Reads a single-row, single-column pragma statement.
core::Status readPragma(const SqliteConnection& db, const char* sql, std::int64_t& value)
{
    std::string error;
    Statement stmt = db.prepare(sql, &error);
    if (!stmt.isValid()) {
        return core::Status::failure(sql, error);
    }
    if (!stmt.step(&error) && !error.empty()) {
        return core::Status::failure(sql, error);
    }
    value = stmt.int64(0);
    return core::Status::success();
}

core::Status readPragma(const SqliteConnection& db, const char* sql, std::string& value)
{
    std::string error;
    Statement stmt = db.prepare(sql, &error);
    if (!stmt.isValid()) {
        return core::Status::failure(sql, error);
    }
    if (!stmt.step(&error) && !error.empty()) {
        return core::Status::failure(sql, error);
    }
    value = stmt.text(0);
    return core::Status::success();
}

bool hasUserTables(const SqliteConnection& db, bool& hasTables)
{
    std::int64_t count = 0;
    if (const core::Status status = readPragma(db,
        "SELECT count(*) FROM sqlite_master WHERE type IN ('table', 'view') AND name NOT LIKE 'sqlite_%'",
        count); !status.ok) {
        return false;
    }
    hasTables = count > 0;
    return true;
}

// Physically copies the database through SQLite's backup API so that WAL
// content is included and the copy is always consistent.
core::Status backupDatabase(const SqliteConnection& db, const std::filesystem::path& target)
{
    sqlite3* destination = nullptr;
    const std::string targetPath = target.string();
    const int rc = sqlite3_open_v2(targetPath.c_str(), &destination,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (rc != SQLITE_OK) {
        const std::string message = destination != nullptr ? sqlite3_errmsg(destination) : sqlite3_errstr(rc);
        if (destination != nullptr) {
            sqlite3_close_v2(destination);
        }
        return core::Status::failure("backup " + targetPath, message);
    }

    sqlite3_backup* backup = sqlite3_backup_init(destination, "main", db.handle(), "main");
    if (backup == nullptr) {
        const std::string message = sqlite3_errmsg(destination);
        sqlite3_close_v2(destination);
        return core::Status::failure("backup " + targetPath, message);
    }
    const int stepRc = sqlite3_backup_step(backup, -1);
    sqlite3_backup_finish(backup);
    sqlite3_close_v2(destination);

    if (stepRc != SQLITE_DONE) {
        std::error_code ignored;
        std::filesystem::remove(target, ignored);
        return core::Status::failure("backup " + targetPath, sqlite3_errstr(stepRc));
    }
    return core::Status::success();
}

// Built-in v0 -> v1 step: a file with tables but no version stamp either
// already carries the v1 objects (an interrupted initialize) or predates the
// ousia schema. Creating the missing v1 objects makes both cases valid; the
// statements run only where the object is absent.
core::Status migrateV0ToV1(SqliteConnection& db)
{
    std::int64_t metaTables = 0;
    if (const core::Status status = readPragma(db,
        "SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name = 'document_meta'", metaTables);
        !status.ok) {
        return status;
    }
    if (metaTables == 0) {
        if (const core::Status status = db.exec(kV1Ddl); !status.ok) {
            return status;
        }
        if (const core::Status status = db.exec(std::string(kV1CellsReadableView)); !status.ok) {
            return status;
        }
    }
    return core::Status::success();
}

// v1 -> v2: the formula moves from the cell to the column (doc 04 section
// 2.1). A column formula is one formula for a whole column, so the single-cell
// formulas of version 1 have no equivalent: each keeps the result it last
// computed, as a literal value, and the user may give the column a formula of
// its own. How many there were is noted in document_meta for the application
// to report; the untouched original stays in the "<path>.bak" backup that
// prepare() made.
core::Status migrateV1ToV2(SqliteConnection& db)
{
    std::int64_t formulas = 0;
    if (const core::Status status = readPragma(db, "SELECT count(*) FROM cells WHERE value_type = 6", formulas);
        !status.ok) {
        return status;
    }
    // The view and the old index name the columns that are about to go.
    if (const core::Status status = db.exec(
        "DROP VIEW IF EXISTS v_cells_readable;"
        "DROP INDEX IF EXISTS idx_cells_formula;"
        "ALTER TABLE table_cols ADD COLUMN formula_source TEXT;"
        "ALTER TABLE table_cols ADD COLUMN formula_ir_json TEXT;"
        "CREATE INDEX idx_table_cols_formula ON table_cols(table_id) WHERE formula_source IS NOT NULL;"
        "UPDATE cells SET"
        " value_type  = cached_type,"
        " num_value   = cached_num,"
        " raw_text    = CASE WHEN cached_type IN (2, 8) THEN cached_text ELSE NULL END,"
        " cached_type = 0, cached_num = NULL, cached_text = NULL"
        " WHERE value_type = 6;"
        "ALTER TABLE cells DROP COLUMN formula_source;"
        "ALTER TABLE cells DROP COLUMN formula_ir_json;");
        !status.ok) {
        return status;
    }
    if (const core::Status status = db.exec(std::string(kV2CellsReadableView)); !status.ok) {
        return status;
    }
    if (formulas == 0) {
        return core::Status::success();
    }
    static constexpr const char* kNote = "INSERT INTO document_meta(key, value) VALUES(?1, ?2)";
    std::string error;
    Statement stmt = db.prepare(kNote, &error);
    if (!stmt.isValid()) {
        return core::Status::failure(kNote, error);
    }
    stmt.bind(1, std::string(kConvertedFormulasMeta));
    stmt.bind(2, std::to_string(formulas));
    if (!stmt.step(&error) && !error.empty()) {
        return core::Status::failure(kNote, error);
    }
    return core::Status::success();
}

// ---- statement helpers of the v2 -> v3 step --------------------------------------------

// Prepares *sql* once, applies *bind* once and steps once.
template <typename Bind>
core::Status runBound(SqliteConnection& db, const char* sql, Bind&& bind)
{
    std::string error;
    Statement stmt = db.prepare(sql, &error);
    if (!stmt.isValid()) {
        return core::Status::failure(sql, error);
    }
    bind(stmt);
    if (!stmt.step(&error) && !error.empty()) {
        return core::Status::failure(sql, error);
    }
    return core::Status::success();
}

// Streams every row of *sql* — with ?1 bound to *argument* — into *rowFn*.
template <typename RowFn>
core::Status queryBound(const SqliteConnection& db, const char* sql, std::int64_t argument, RowFn&& rowFn)
{
    std::string error;
    Statement stmt = db.prepare(sql, &error);
    if (!stmt.isValid()) {
        return core::Status::failure(sql, error);
    }
    stmt.bind(1, argument);
    while (stmt.step(&error)) {
        rowFn(stmt);
    }
    if (!error.empty()) {
        return core::Status::failure(sql, error);
    }
    return core::Status::success();
}

// The largest id the document hands out, over every table that has one: the
// next one is free for the migration to use.
core::Status nextDocumentId(const SqliteConnection& db, std::int64_t& id)
{
    return readPragma(db,
        "SELECT COALESCE(MAX(m), 0) FROM ("
        " SELECT MAX(id) AS m FROM table_rows UNION ALL SELECT MAX(id) FROM table_cols"
        " UNION ALL SELECT MAX(id) FROM canvas_objects UNION ALL SELECT MAX(id) FROM sheets"
        " UNION ALL SELECT MAX(id) FROM merged_ranges UNION ALL SELECT MAX(id) FROM conditional_rules"
        " UNION ALL SELECT MAX(id) FROM custom_functions UNION ALL SELECT MAX(id) FROM sql_queries)",
        id);
}

core::Status noteMigration(SqliteConnection& db, std::string_view key, const std::string& value)
{
    static constexpr const char* kNote = "INSERT INTO document_meta(key, value) VALUES(?1, ?2)";
    std::string error;
    Statement stmt = db.prepare(kNote, &error);
    if (!stmt.isValid()) {
        return core::Status::failure(kNote, error);
    }
    stmt.bind(1, std::string(key));
    stmt.bind(2, value);
    if (!stmt.step(&error) && !error.empty()) {
        return core::Status::failure(kNote, error);
    }
    return core::Status::success();
}

// v2 -> v3: one fixed header row per table, row 0, with no header columns
// (doc 03 section 4). The last header row — the one whose text names the
// columns — becomes that row and moves to the top: its cells move from cells
// to header_cells. Header rows above it have no place any more and become data
// rows, content and all, right under the header. A table without a header row
// gets an empty one. What was done is noted in document_meta for the
// application to report — always: every table of version 2 had header columns,
// so every table looks different afterwards, and the rows are numbered anew.
// The untouched original stays in the "<path>.bak" backup that prepare() made.
core::Status migrateV2ToV3(SqliteConnection& db)
{
    if (const core::Status status = db.exec(std::string(kV3HeaderCells)); !status.ok) {
        return status;
    }

    struct TableRecord {
        std::int64_t id = 0;
        std::int64_t headerRows = 0;
    };
    std::vector<TableRecord> tables;
    {
        static constexpr const char* kTables = "SELECT object_id, header_rows FROM tables ORDER BY object_id";
        std::string error;
        Statement stmt = db.prepare(kTables, &error);
        if (!stmt.isValid()) {
            return core::Status::failure(kTables, error);
        }
        while (stmt.step(&error)) {
            tables.push_back(TableRecord{stmt.int64(0), stmt.int64(1)});
        }
        if (!error.empty()) {
            return core::Status::failure(kTables, error);
        }
    }

    std::int64_t nextId = 0;
    std::int64_t addedHeaders = 0;
    std::int64_t convertedRows = 0;
    using RowKey = std::pair<std::int64_t, std::int64_t>; // a row's id and order key
    // The first rows of a table, in order: at most as many as version 2 let a
    // header band have.
    static constexpr const char* kRows =
        "SELECT id, order_key FROM table_rows WHERE table_id = ?1 ORDER BY order_key, id LIMIT 5";
    static constexpr const char* kMaxKey = "SELECT COALESCE(MAX(order_key), 0) FROM table_rows WHERE table_id = ?1";
    static constexpr const char* kRekey = "UPDATE table_rows SET order_key = ?2 WHERE id = ?1";
    static constexpr const char* kInsertHeaderRow =
        "INSERT INTO table_rows(id, table_id, order_key, height, hidden, filtered_out, default_style_id)"
        " SELECT ?1, t.object_id, ?2, t.default_row_height, 0, 0, NULL FROM tables t WHERE t.object_id = ?3";
    static constexpr const char* kMoveHeaderCells =
        // A header cell is a literal; should one carry a cached result, the
        // result is what it shows.
        "INSERT INTO header_cells(table_id, col_id, value_type, num_value, raw_text, error_code, error_message,"
        " style_id, format_id, control_json, updated_at)"
        " SELECT table_id, col_id,"
        " CASE value_type WHEN 6 THEN cached_type ELSE value_type END,"
        " CASE value_type WHEN 6 THEN cached_num ELSE num_value END,"
        " CASE WHEN value_type = 6 AND cached_type IN (2, 8) THEN cached_text ELSE raw_text END,"
        " error_code, error_message, style_id, format_id, control_json, updated_at"
        " FROM cells WHERE table_id = ?1 AND row_id = ?2";
    static constexpr const char* kDeleteHeaderCells = "DELETE FROM cells WHERE table_id = ?1 AND row_id = ?2";
    // A merge that reaches into the header row from below or above has no
    // place: the header row is one row now and merges with nothing outside
    // it. A merge inside the header row — a title over several columns —
    // stays what it was.
    static constexpr const char* kDeleteHeaderMerges =
        "DELETE FROM merged_ranges WHERE table_id = ?1 AND start_row_id != end_row_id"
        " AND (start_row_id = ?2 OR end_row_id = ?2)";

    // An empty header row on top of *rows*, the table's first rows in order.
    // Above the first row the gap buffer continues downwards.
    const auto addEmptyHeader = [&](std::int64_t tableId, const std::vector<RowKey>& rows) -> core::Status {
        if (nextId == 0) {
            if (const core::Status status = nextDocumentId(db, nextId); !status.ok) {
                return status;
            }
        }
        const std::int64_t key = rows.empty() ? 0 : rows.front().second - core::Table::kOrderKeyStep;
        if (const core::Status status = runBound(db, kInsertHeaderRow, [&](Statement& stmt) {
                stmt.bind(1, ++nextId);
                stmt.bind(2, key);
                stmt.bind(3, tableId);
            }); !status.ok) {
            return status;
        }
        ++addedHeaders;
        return core::Status::success();
    };
    const auto rekey = [&](std::int64_t rowId, std::int64_t key) {
        return runBound(db, kRekey, [&](Statement& stmt) {
            stmt.bind(1, rowId);
            stmt.bind(2, key);
        });
    };

    for (const TableRecord& table : tables) {
        std::vector<RowKey> rows;
        if (const core::Status status = queryBound(db, kRows, table.id, [&rows](const Statement& stmt) {
                rows.emplace_back(stmt.int64(0), stmt.int64(1));
            }); !status.ok) {
            return status;
        }

        std::size_t headerRows = static_cast<std::size_t>(table.headerRows);
        if (headerRows > rows.size()) {
            headerRows = rows.size(); // as the model clamped it
        }
        if (headerRows == 0) {
            // No header row — or none left in a table without rows.
            if (const core::Status status = addEmptyHeader(table.id, rows); !status.ok) {
                return status;
            }
            continue;
        }

        const RowKey header = rows[headerRows - 1];
        const auto bindTableAndRow = [&](Statement& stmt) {
            stmt.bind(1, table.id);
            stmt.bind(2, header.first);
        };
        if (const core::Status status = runBound(db, kMoveHeaderCells, bindTableAndRow); !status.ok) {
            return status;
        }
        if (const core::Status status = runBound(db, kDeleteHeaderCells, bindTableAndRow); !status.ok) {
            return status;
        }
        if (const core::Status status = runBound(db, kDeleteHeaderMerges, bindTableAndRow); !status.ok) {
            return status;
        }

        if (headerRows > 1) {
            // The rows above the header were before it; now they follow it.
            // The header takes the first key and the others move down one
            // place: the keys change owners, none is made or lost. The
            // header steps out of the way first — beyond every key of the
            // table — since the key it takes is still in use.
            std::int64_t maxKey = 0;
            if (const core::Status status = queryBound(db, kMaxKey, table.id, [&maxKey](const Statement& stmt) {
                    maxKey = stmt.int64(0);
                }); !status.ok) {
                return status;
            }
            if (const core::Status status = rekey(header.first, maxKey + core::Table::kOrderKeyStep); !status.ok) {
                return status;
            }
            for (std::size_t i = headerRows - 1; i-- > 0;) {
                if (const core::Status status = rekey(rows[i].first, rows[i + 1].second); !status.ok) {
                    return status;
                }
            }
            if (const core::Status status = rekey(header.first, rows.front().second); !status.ok) {
                return status;
            }
        }
        convertedRows += static_cast<std::int64_t>(headerRows - 1);
    }

    if (const core::Status status = db.exec(
            "DROP VIEW IF EXISTS v_cells_readable;"
            "ALTER TABLE tables DROP COLUMN header_rows;"
            "ALTER TABLE tables DROP COLUMN header_cols;"
            "ALTER TABLE tables DROP COLUMN freeze_header_cols;"); !status.ok) {
        return status;
    }
    if (const core::Status status = db.exec(std::string(kV3CellsReadableView)); !status.ok) {
        return status;
    }
    return noteMigration(db, kMigratedHeaderMeta,
        "{\"addedHeaders\":" + std::to_string(addedHeaders) + ",\"convertedRows\":" + std::to_string(convertedRows) + "}");
}

const std::vector<SchemaMigrator::MigrationStep>& defaultSteps()
{
    static const std::vector<SchemaMigrator::MigrationStep> kSteps = {
        {0, 1, "migrate_v0_to_v1", &migrateV0ToV1},
        {1, 2, "migrate_v1_to_v2", &migrateV1ToV2},
        {2, 3, "migrate_v2_to_v3", &migrateV2ToV3},
    };
    return kSteps;
}

std::vector<SchemaMigrator::MigrationStep>& registry()
{
    static std::vector<SchemaMigrator::MigrationStep> steps = defaultSteps();
    return steps;
}

} // namespace

const std::vector<SchemaMigrator::MigrationStep>& SchemaMigrator::migrationSteps()
{
    return registry();
}

void SchemaMigrator::setMigrationSteps(std::vector<MigrationStep> steps)
{
    registry() = steps.empty() ? defaultSteps() : std::move(steps);
}

core::Status SchemaMigrator::initialize(SqliteConnection& db)
{
    bool hasTables = true;
    if (!hasUserTables(db, hasTables)) {
        return core::Status::failure("initialize", db.lastError());
    }
    if (hasTables) {
        return core::Status::failure("initialize", "database already holds tables");
    }
    // Encoding can only be chosen while the database is still empty.
    if (const core::Status status = db.exec("PRAGMA encoding = 'UTF-8'"); !status.ok) {
        return status;
    }
    if (const core::Status status = db.exec(kV3Ddl); !status.ok) {
        return status;
    }
    if (const core::Status status = db.exec(std::string(kV3CellsReadableView)); !status.ok) {
        return status;
    }
    if (const core::Status status = db.exec("PRAGMA application_id = 0x4F534854"); !status.ok) {
        return status;
    }
    if (const core::Status status = db.exec("PRAGMA user_version = "
        + std::to_string(kSchemaVersion)); !status.ok) {
        return status;
    }
    std::string encoding;
    if (const core::Status status = readPragma(db, "PRAGMA encoding", encoding); !status.ok) {
        return status;
    }
    if (encoding != "UTF-8") {
        return core::Status::failure("initialize", "database encoding is " + encoding + ", expected UTF-8");
    }
    return core::Status::success();
}

core::Status SchemaMigrator::prepare(SqliteConnection& db, const std::string& logPath, std::string* log)
{
    return prepareTo(db, kSchemaVersion, logPath, log);
}

core::Status SchemaMigrator::prepareTo(SqliteConnection& db, int targetVersion, const std::string& logPath,
    std::string* log)
{
    std::int64_t applicationId = 0;
    if (const core::Status status = readPragma(db, "PRAGMA application_id", applicationId); !status.ok) {
        return status;
    }
    std::int64_t userVersion = 0;
    if (const core::Status status = readPragma(db, "PRAGMA user_version", userVersion); !status.ok) {
        return status;
    }
    std::string encoding;
    if (const core::Status status = readPragma(db, "PRAGMA encoding", encoding); !status.ok) {
        return status;
    }

    const std::filesystem::path documentPath = logPath.empty() ? db.path() : std::filesystem::path(logPath);

    bool hasTables = true;
    if (!hasUserTables(db, hasTables)) {
        return core::Status::failure("prepare", db.lastError());
    }
    if (!hasTables) {
        if (const core::Status status = initialize(db); !status.ok) {
            return status;
        }
        appendLog(log, "initialised new .ousia schema (version " + std::to_string(kSchemaVersion) + ")");
        return core::Status::success();
    }

    // A foreign application_id means the file belongs to another program; we
    // must never touch it.
    if (applicationId != kApplicationId && applicationId != 0) {
        char idText[32]; // 16 hex digits at most, and the terminating zero
        std::snprintf(idText, sizeof(idText), "%llx", static_cast<unsigned long long>(applicationId));
        return core::Status::failure("prepare",
            "file is not an OusiaSheets document (application_id 0x" + std::string(idText) + ")");
    }
    if (encoding != "UTF-8") {
        return core::Status::failure("prepare", "database encoding is " + encoding + ", expected UTF-8");
    }
    if (userVersion > targetVersion) {
        // Protect newer documents: refuse without writing a single byte.
        return core::Status::failure("prepare", "this document uses schema version "
            + std::to_string(userVersion) + ", which is newer than this version of OusiaSheets supports ("
            + std::to_string(targetVersion) + "). Please upgrade OusiaSheets to open it.");
    }
    if (userVersion == targetVersion) {
        appendLog(log, "schema is current (version " + std::to_string(targetVersion) + ")");
        return core::Status::success();
    }

    // Older schema: collect the migration chain first so an incomplete
    // registry is detected before anything is modified.
    const std::vector<MigrationStep>& steps = registry();
    std::vector<const MigrationStep*> chain;
    for (int version = static_cast<int>(userVersion); version < targetVersion;) {
        const auto it = std::find_if(steps.begin(), steps.end(),
            [version](const MigrationStep& step) { return step.fromVersion == version; });
        if (it == steps.end()) {
            return core::Status::failure("prepare", "no migration path from schema version "
                + std::to_string(version));
        }
        chain.push_back(&*it);
        version = it->toVersion;
    }

    // Back up before the first migration statement runs. An existing backup
    // is kept: it preserves the oldest reachable state across retries.
    const std::filesystem::path backupPath = documentPath.string() + ".bak";
    if (!std::filesystem::exists(backupPath)) {
        if (const core::Status status = backupDatabase(db, backupPath); !status.ok) {
            return status;
        }
        appendLog(log, "backed up document to " + backupPath.string());
    } else {
        appendLog(log, "kept existing backup " + backupPath.string());
    }

    // All steps plus the final version stamps run inside ONE transaction; any
    // failure rolls back and leaves the file exactly as it was.
    Transaction transaction(db);
    for (const MigrationStep* step : chain) {
        if (const core::Status status = step->apply(db); !status.ok) {
            return core::Status::failure(std::string(step->name), status.message);
        }
        appendLog(log, std::string("migration step ") + step->name + " (v"
            + std::to_string(step->fromVersion) + " -> v" + std::to_string(step->toVersion) + ")");
    }
    if (applicationId != kApplicationId) {
        if (const core::Status status = db.exec("PRAGMA application_id = 0x4F534854"); !status.ok) {
            return status;
        }
    }
    if (const core::Status status = db.exec("PRAGMA user_version = " + std::to_string(targetVersion)); !status.ok) {
        return status;
    }
    if (const core::Status status = transaction.commit(); !status.ok) {
        return status;
    }
    appendLog(log, "schema migrated to version " + std::to_string(targetVersion));
    return core::Status::success();
}

core::Status SchemaMigrator::userVersion(const SqliteConnection& db, int& version)
{
    std::int64_t value = 0;
    if (const core::Status status = readPragma(db, "PRAGMA user_version", value); !status.ok) {
        return status;
    }
    version = static_cast<int>(value);
    return core::Status::success();
}

core::Status SchemaMigrator::applicationId(const SqliteConnection& db, int& applicationId)
{
    std::int64_t value = 0;
    if (const core::Status status = readPragma(db, "PRAGMA application_id", value); !status.ok) {
        return status;
    }
    applicationId = static_cast<int>(value);
    return core::Status::success();
}

} // namespace ousia::storage
