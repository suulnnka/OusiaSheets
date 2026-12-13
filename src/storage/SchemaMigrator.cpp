#include "storage/SchemaMigrator.h"

#include <sqlite3.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ousia::storage {

namespace {

// The complete schema DDL of version 1 (doc 03 section 4), verbatim: every
// CHECK constraint, default and index is part of the file format.
constexpr std::string_view kV1Ddl = R"SQL(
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
    scope_json  TEXT    NOT NULL,
    priority    INTEGER NOT NULL DEFAULT 0,
    rule_kind   TEXT    NOT NULL,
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

// External SQL interop view (doc 03 section 6), verbatim.
constexpr std::string_view kCellsReadableView = R"SQL(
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
        if (const core::Status status = db.exec(std::string(kV1Ddl)); !status.ok) {
            return status;
        }
        if (const core::Status status = db.exec(std::string(kCellsReadableView)); !status.ok) {
            return status;
        }
    }
    return core::Status::success();
}

const std::vector<SchemaMigrator::MigrationStep>& defaultSteps()
{
    static const std::vector<SchemaMigrator::MigrationStep> kSteps = {
        {0, 1, "migrate_v0_to_v1", &migrateV0ToV1},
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
    if (const core::Status status = db.exec(std::string(kV1Ddl)); !status.ok) {
        return status;
    }
    if (const core::Status status = db.exec(std::string(kCellsReadableView)); !status.ok) {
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
