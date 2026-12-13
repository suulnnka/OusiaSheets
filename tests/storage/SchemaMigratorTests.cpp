#include <catch2/catch_all.hpp>

#include "storage/SchemaMigrator.h"

#include "TestHelpers.h"

#include <filesystem>

using namespace ousia;
using namespace ousia::core;
using namespace ousia::storage;
using namespace storage_tests;

namespace {

// Restores the built-in migration registry when the test ends.
struct StepGuard {
    ~StepGuard() { SchemaMigrator::setMigrationSteps({}); }
};

// Every table, index and view the V2 schema must contain (doc 03 section 4/6).
constexpr const char* kRequiredTables[] = {
    "document_meta", "sheets", "canvas_objects", "cell_styles", "cell_formats", "tables",
    "table_rows", "table_cols", "cells", "merged_ranges", "conditional_rules", "charts",
    "custom_functions", "sql_queries", "query_tables", "media_assets",
};

constexpr const char* kRequiredIndexes[] = {
    "idx_sheets_order", "idx_canvas_objects_sheet", "idx_table_rows_order", "idx_table_cols_order",
    "idx_table_cols_formula", "idx_merged_ranges_table",
};

void requireSchemaObject(SqliteConnection& db, const char* name, const char* type)
{
    std::string sql = "SELECT count(*) FROM sqlite_master WHERE name = '" + std::string(name)
        + "' AND type = '" + type + "'";
    INFO(sql);
    CHECK(rowCount(db, sql.c_str()) == 1);
}

// How many columns a table has with *name* ("pragma_table_info").
long columnExists(SqliteConnection& db, const char* table, const char* column)
{
    const std::string sql = std::string("SELECT count(*) FROM pragma_table_info('") + table + "') WHERE name='" + column + "'";
    return rowCount(db, sql.c_str());
}

// A file as version 1 of the format wrote it (doc 03, before the formulas
// moved to the columns): one sheet, a table "预算" with a header row and two
// data rows, two columns. Three cells carry single-cell formulas.
void makeV1File(SqliteConnection& db)
{
    REQUIRE_OK(SchemaMigrator::initialize(db));
    REQUIRE_OK(db.exec(
        "DROP VIEW v_cells_readable;"
        "DROP INDEX idx_table_cols_formula;"
        "ALTER TABLE table_cols DROP COLUMN formula_ir_json;"
        "ALTER TABLE table_cols DROP COLUMN formula_source;"
        "ALTER TABLE cells ADD COLUMN formula_source TEXT;"
        "ALTER TABLE cells ADD COLUMN formula_ir_json TEXT;"
        "CREATE INDEX idx_cells_formula ON cells(table_id) WHERE value_type = 6;"
        "PRAGMA user_version = 1;"
        "INSERT INTO sheets(id, name, order_key, created_at, updated_at) VALUES (1, '概览', 0, 1, 1);"
        "INSERT INTO canvas_objects(id, sheet_id, obj_type, name) VALUES (10, 1, 'table', '预算');"
        "INSERT INTO tables(object_id) VALUES (10);"
        "INSERT INTO table_rows(id, table_id, order_key) VALUES (100, 10, 0), (101, 10, 65536), (102, 10, 131072);"
        "INSERT INTO table_cols(id, table_id, order_key) VALUES (200, 10, 0), (201, 10, 65536);"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, raw_text) VALUES (10, 100, 200, 2, '数量'), (10, 100, 201, 2, '小计');"));
    REQUIRE_OK(db.exec(std::string("INSERT INTO cells(table_id, row_id, col_id, value_type, formula_source, formula_ir_json, cached_type, cached_num)"
        " VALUES (10, 101, 200, 6, '10 * 4', '{\"version\":1}', 1, 40.0);")));
    REQUIRE_OK(db.exec(std::string("INSERT INTO cells(table_id, row_id, col_id, value_type, formula_source, formula_ir_json, cached_type, error_code, error_message)"
        " VALUES (10, 101, 201, 6, '1 / 0', '{\"version\":1}', 7, ") + std::to_string(static_cast<int>(ErrorCode::DivByZero)) + ", 'division by zero');"));
    // A formula that never ran has no result to keep.
    REQUIRE_OK(db.exec("INSERT INTO cells(table_id, row_id, col_id, value_type, formula_source, cached_type)"
        " VALUES (10, 102, 200, 6, 'A2 + 1', 0);"));
    REQUIRE_OK(db.exec("INSERT INTO cells(table_id, row_id, col_id, value_type, num_value) VALUES (10, 102, 201, 1, 2.5);"));
}

// A legacy "version 0" file: tables present, no version stamp.
void makeLegacyV0File(SqliteConnection& db, const std::filesystem::path& file)
{
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWriteCreate));
    REQUIRE_OK(db.exec("CREATE TABLE user_pref(key TEXT PRIMARY KEY, value TEXT)"));
    REQUIRE_OK(db.exec("INSERT INTO user_pref VALUES ('theme', 'dark')"));
    int version = -1;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == 0);
}

} // namespace

TEST_CASE("initialize creates the complete V2 schema", "[storage][migrator]")
{
    TempDir dir("migrator-initialize");
    SqliteConnection db;
    REQUIRE_OK(db.open(dir.file("doc.ousia"), SqliteConnection::OpenMode::ReadWriteCreate));
    REQUIRE_OK(SchemaMigrator::initialize(db));

    int applicationId = 0;
    REQUIRE_OK(SchemaMigrator::applicationId(db, applicationId));
    CHECK(applicationId == 0x4F534854);
    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == SchemaMigrator::kSchemaVersion);
    CHECK(queryText(db, "PRAGMA encoding").value_or("") == "UTF-8");

    for (const char* table : kRequiredTables) {
        requireSchemaObject(db, table, "table");
    }
    for (const char* index : kRequiredIndexes) {
        requireSchemaObject(db, index, "index");
    }
    requireSchemaObject(db, "v_cells_readable", "view");

    // A formula is a property of the column (doc 04 section 2.1): the columns
    // carry it, a cell carries nothing but a value — or, marked as computed,
    // the cached result of its column's formula.
    CHECK(SchemaMigrator::kSchemaVersion == core::DocumentModel::kSchemaVersion);
    CHECK(columnExists(db, "table_cols", "formula_source") == 1);
    CHECK(columnExists(db, "table_cols", "formula_ir_json") == 1);
    CHECK(columnExists(db, "cells", "formula_source") == 0);
    CHECK(columnExists(db, "cells", "formula_ir_json") == 0);
    CHECK(columnExists(db, "cells", "cached_type") == 1);
    CHECK(rowCount(db, "SELECT count(*) FROM pragma_table_info('v_cells_readable') WHERE name='col_formula_source'") == 1);
    CHECK(rowCount(db, "SELECT count(*) FROM pragma_table_info('v_cells_readable') WHERE name='formula_source'") == 0);
}

TEST_CASE("initialize refuses a database that already holds tables", "[storage][migrator]")
{
    TempDir dir("migrator-initialize-refuses");
    SqliteConnection db;
    REQUIRE_OK(db.open(dir.file("doc.ousia"), SqliteConnection::OpenMode::ReadWriteCreate));
    REQUIRE_OK(db.exec("CREATE TABLE something_else(x)"));
    CHECK_FALSE(SchemaMigrator::initialize(db).ok);
}

TEST_CASE("prepare initialises an empty file and accepts a current file", "[storage][migrator]")
{
    TempDir dir("migrator-prepare-empty");
    std::filesystem::path file = dir.file("doc.ousia");
    {
        SqliteConnection db;
        REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWriteCreate));
        std::string log;
        REQUIRE_OK(SchemaMigrator::prepare(db, file.string(), &log));
        CHECK(log.find("initialised") != std::string::npos);
    }
    {
        SqliteConnection db;
        REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
        std::string log;
        REQUIRE_OK(SchemaMigrator::prepare(db, file.string(), &log));
        CHECK(log.find("schema is current") != std::string::npos);
        int version = 0;
        REQUIRE_OK(SchemaMigrator::userVersion(db, version));
        CHECK(version == SchemaMigrator::kSchemaVersion);
    }
    // The default log pointer is optional.
    {
        SqliteConnection db;
        REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
        REQUIRE_OK(SchemaMigrator::prepare(db, file.string()));
    }
}

TEST_CASE("prepare refuses a newer schema and never modifies the file", "[storage][migrator]")
{
    TempDir dir("migrator-newer-refused");
    std::filesystem::path file = dir.file("doc.ousia");
    {
        SqliteConnection db;
        REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWriteCreate));
        REQUIRE_OK(SchemaMigrator::initialize(db));
        REQUIRE_OK(db.exec("PRAGMA user_version = 99"));
        db.close();
    }
    const std::string bytesBefore = readFileBytes(file);
    REQUIRE_FALSE(bytesBefore.empty());

    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string log;
    const core::Status status = SchemaMigrator::prepare(db, file.string(), &log);
    CHECK_FALSE(status.ok);
    CHECK(status.message.find("upgrade OusiaSheets") != std::string::npos);
    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == 99); // untouched
    db.close();
    CHECK(readFileBytes(file) == bytesBefore);
}

TEST_CASE("prepare refuses a foreign application_id", "[storage][migrator]")
{
    TempDir dir("migrator-foreign-refused");
    std::filesystem::path file = dir.file("doc.ousia");
    {
        SqliteConnection db;
        REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWriteCreate));
        REQUIRE_OK(SchemaMigrator::initialize(db));
        REQUIRE_OK(db.exec("PRAGMA application_id = 1095906502")); // some other program
        db.close();
    }
    const std::string bytesBefore = readFileBytes(file);

    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    const core::Status status = SchemaMigrator::prepare(db, file.string());
    CHECK_FALSE(status.ok);
    CHECK(status.message.find("not an OusiaSheets document") != std::string::npos);
    int applicationId = 0;
    REQUIRE_OK(SchemaMigrator::applicationId(db, applicationId));
    CHECK(applicationId == 1095906502); // untouched
    db.close();
    CHECK(readFileBytes(file) == bytesBefore);
}

TEST_CASE("prepare backs up a legacy file before migrating it", "[storage][migrator]")
{
    TempDir dir("migrator-legacy");
    std::filesystem::path file = dir.file("doc.ousia");
    {
        SqliteConnection db;
        makeLegacyV0File(db, file);
        db.close();
    }
    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string log;
    REQUIRE_OK(SchemaMigrator::prepare(db, file.string(), &log));

    // Backup next to the document, holding the pre-migration content.
    const auto backup = dir.file("doc.ousia.bak");
    CHECK(std::filesystem::exists(backup));
    {
        SqliteConnection backupDb;
        REQUIRE_OK(backupDb.open(backup, SqliteConnection::OpenMode::ReadOnly));
        CHECK(rowCount(backupDb, "SELECT count(*) FROM sqlite_master WHERE name='document_meta'") == 0);
        CHECK(rowCount(backupDb, "SELECT count(*) FROM user_pref") == 1);
        backupDb.close();
    }

    // The migrated file is a valid current OusiaSheets schema.
    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == SchemaMigrator::kSchemaVersion);
    int applicationId = 0;
    REQUIRE_OK(SchemaMigrator::applicationId(db, applicationId));
    CHECK(applicationId == SchemaMigrator::kApplicationId);
    CHECK(rowCount(db, "SELECT count(*) FROM sqlite_master WHERE name='document_meta'") == 1);
    CHECK(rowCount(db, "SELECT count(*) FROM user_pref") == 1); // legacy data preserved
    CHECK(log.find("backed up") != std::string::npos);
    CHECK(log.find("migrate_v0_to_v1") != std::string::npos);
    db.close();

    // Reopening a migrated file is a no-op and keeps the existing backup.
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string secondLog;
    REQUIRE_OK(SchemaMigrator::prepare(db, file.string(), &secondLog));
    CHECK(secondLog.find("schema is current") != std::string::npos);
    CHECK_FALSE(secondLog.find("backed up") != std::string::npos);
}

TEST_CASE("a version 1 file is migrated: single-cell formulas become values", "[storage][migrator]")
{
    TempDir dir("migrator-v1");
    const std::filesystem::path file = dir.file("doc.ousia");
    {
        SqliteConnection db;
        REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWriteCreate));
        makeV1File(db);
        int version = 0;
        REQUIRE_OK(SchemaMigrator::userVersion(db, version));
        REQUIRE(version == 1);
        db.close();
    }

    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string log;
    REQUIRE_OK(SchemaMigrator::prepare(db, file.string(), &log));
    CHECK(log.find("migrate_v1_to_v2") != std::string::npos);
    CHECK(log.find("backed up") != std::string::npos);

    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == 2);
    requireSchemaObject(db, "idx_table_cols_formula", "index");
    CHECK(rowCount(db, "SELECT count(*) FROM sqlite_master WHERE name='idx_cells_formula'") == 0);
    requireSchemaObject(db, "v_cells_readable", "view");
    CHECK(columnExists(db, "table_cols", "formula_source") == 1);
    CHECK(columnExists(db, "table_cols", "formula_ir_json") == 1);
    CHECK(columnExists(db, "cells", "formula_source") == 0);
    CHECK(columnExists(db, "cells", "formula_ir_json") == 0);

    // A column formula is one formula for a whole column: the single-cell
    // formulas of version 1 have no equivalent. Each keeps the result it last
    // computed, as a literal; one that never ran keeps nothing.
    const std::string cell = "FROM cells WHERE row_id=";
    CHECK(queryInt(db, ("SELECT value_type " + cell + "101 AND col_id=200").c_str()).value_or(-1)
        == static_cast<int>(CellValueType::Number));
    CHECK(queryText(db, ("SELECT num_value " + cell + "101 AND col_id=200").c_str()).value_or("") == "40.0");
    CHECK(queryInt(db, ("SELECT value_type " + cell + "101 AND col_id=201").c_str()).value_or(-1)
        == static_cast<int>(CellValueType::Error));
    CHECK(queryText(db, ("SELECT error_message " + cell + "101 AND col_id=201").c_str()).value_or("") == "division by zero");
    CHECK(queryInt(db, ("SELECT value_type " + cell + "102 AND col_id=200").c_str()).value_or(-1)
        == static_cast<int>(CellValueType::Empty));
    CHECK(queryInt(db, ("SELECT value_type " + cell + "102 AND col_id=201").c_str()).value_or(-1)
        == static_cast<int>(CellValueType::Number));
    CHECK(rowCount(db, "SELECT count(*) FROM cells WHERE cached_type != 0 OR cached_num IS NOT NULL OR cached_text IS NOT NULL") == 0);
    // No column received a formula, and how many there were is on record for
    // the application to report.
    CHECK(rowCount(db, "SELECT count(*) FROM table_cols WHERE formula_source IS NOT NULL") == 0);
    CHECK(queryText(db, "SELECT value FROM document_meta WHERE key='migrated_cell_formulas'").value_or("") == "3");
    CHECK(rowCount(db, "SELECT count(*) FROM v_cells_readable") == 6);
    CHECK(rowCount(db, "SELECT count(*) FROM v_cells_readable WHERE col_formula_source IS NOT NULL") == 0);

    // The file as it was stays in the backup.
    {
        SqliteConnection backup;
        REQUIRE_OK(backup.open(dir.file("doc.ousia.bak"), SqliteConnection::OpenMode::ReadOnly));
        int oldVersion = 0;
        REQUIRE_OK(SchemaMigrator::userVersion(backup, oldVersion));
        CHECK(oldVersion == 1);
        CHECK(columnExists(backup, "cells", "formula_source") == 1);
        CHECK(queryInt(backup, "SELECT count(*) FROM cells WHERE value_type = 6").value_or(0) == 3);
    }

    // Opening it again finds the schema current.
    db.close();
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string secondLog;
    REQUIRE_OK(SchemaMigrator::prepare(db, file.string(), &secondLog));
    CHECK(secondLog.find("schema is current") != std::string::npos);
    db.close();
}

TEST_CASE("a version 1 file without formulas is migrated silently", "[storage][migrator]")
{
    TempDir dir("migrator-v1-plain");
    const std::filesystem::path file = dir.file("doc.ousia");
    {
        SqliteConnection db;
        REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWriteCreate));
        makeV1File(db);
        REQUIRE_OK(db.exec("DELETE FROM cells WHERE value_type = 6"));
        db.close();
    }
    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string log;
    REQUIRE_OK(SchemaMigrator::prepare(db, file.string(), &log));
    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == 2);
    CHECK(rowCount(db, "SELECT count(*) FROM document_meta WHERE key='migrated_cell_formulas'") == 0);
    db.close();
}

TEST_CASE("migration steps run in order and see the backup", "[storage][migrator]")
{
    StepGuard guard;
    TempDir dir("migrator-chain");
    std::filesystem::path file = dir.file("doc.ousia");
    const auto backup = dir.file("doc.ousia.bak");

    static std::filesystem::path backupSeenByStep;
    backupSeenByStep = backup;

    // step b only runs if the backup already exists: proves the backup is
    // created before the first migration statement. It also writes into the
    // table created by step a: proves the steps run in order.
    SchemaMigrator::setMigrationSteps({
        {0, 1, "migrate_v0_to_v1_step_a",
            [](SqliteConnection& db) {
                if (const core::Status status = db.exec("CREATE TABLE step_one(x TEXT)"); !status.ok) {
                    return status;
                }
                return db.exec("INSERT INTO step_one VALUES ('first')");
            }},
        {1, 2, "migrate_v1_to_v2_step_b",
            [](SqliteConnection&) {
                if (!std::filesystem::exists(backupSeenByStep)) {
                    return core::Status::failure("backup was not created before migrating");
                }
                return core::Status::success();
            }},
    });

    {
        SqliteConnection db;
        makeLegacyV0File(db, file);
        db.close();
    }
    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string log;
    REQUIRE_OK(SchemaMigrator::prepareTo(db, 2, file.string(), &log));

    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == 2);
    CHECK(std::filesystem::exists(backup));
    CHECK(rowCount(db, "SELECT count(*) FROM step_one WHERE x = 'first'") == 1);
    CHECK(log.find("migrate_v0_to_v1_step_a") != std::string::npos);
    CHECK(log.find("migrate_v1_to_v2_step_b") != std::string::npos);
    CHECK(log.find("backed up") != std::string::npos);
    db.close();
}

TEST_CASE("a failing migration step leaves the file untouched", "[storage][migrator]")
{
    StepGuard guard;
    TempDir dir("migrator-failure");
    std::filesystem::path file = dir.file("doc.ousia");

    SchemaMigrator::setMigrationSteps({
        {0, 1, "migrate_v0_to_v1_ok",
            [](SqliteConnection& db) {
                if (const core::Status status = db.exec("CREATE TABLE step_one(x TEXT)"); !status.ok) {
                    return status;
                }
                return db.exec("INSERT INTO step_one VALUES ('first')");
            }},
        {1, 2, "migrate_v1_to_v2_boom",
            [](SqliteConnection&) { return core::Status::failure("simulated migration failure"); }},
    });

    {
        SqliteConnection db;
        makeLegacyV0File(db, file);
        db.close();
    }
    const std::string bytesBefore = readFileBytes(file);

    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string log;
    const core::Status status = SchemaMigrator::prepareTo(db, 2, file.string(), &log);
    CHECK_FALSE(status.ok);
    CHECK(status.message.find("simulated migration failure") != std::string::npos);

    // The successful first step was rolled back as well: all steps share one
    // transaction, and the version stamps never happened.
    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == 0);
    CHECK(rowCount(db, "SELECT count(*) FROM sqlite_master WHERE name='step_one'") == 0);
    CHECK(rowCount(db, "SELECT count(*) FROM sqlite_master WHERE name='document_meta'") == 0);
    CHECK(rowCount(db, "SELECT count(*) FROM user_pref") == 1);
    db.close();
    CHECK(readFileBytes(file) == bytesBefore);

    // The backup was still written (it precedes the migration attempt).
    CHECK(std::filesystem::exists(dir.file("doc.ousia.bak")));
}

TEST_CASE("a missing migration step is detected before touching the file", "[storage][migrator]")
{
    StepGuard guard;
    TempDir dir("migrator-no-path");
    std::filesystem::path file = dir.file("doc.ousia");

    SchemaMigrator::setMigrationSteps({
        // no 0 -> 1 step: the chain cannot start
        {5, 6, "migrate_v5_to_v6", [](SqliteConnection&) { return core::Status::success(); }},
    });

    {
        SqliteConnection db;
        makeLegacyV0File(db, file);
        db.close();
    }
    const std::string bytesBefore = readFileBytes(file);

    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    CHECK_FALSE(SchemaMigrator::prepareTo(db, 6, file.string()).ok);
    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == 0);
    db.close();
    CHECK(readFileBytes(file) == bytesBefore);
    CHECK_FALSE(std::filesystem::exists(dir.file("doc.ousia.bak")));
}
