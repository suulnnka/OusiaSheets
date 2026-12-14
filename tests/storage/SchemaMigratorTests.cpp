#include <catch2/catch_all.hpp>

#include "storage/DocumentRepository.h"
#include "storage/SchemaMigrator.h"

#include "TestHelpers.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

using namespace ousia;
using namespace ousia::core;
using namespace ousia::storage;
using namespace storage_tests;

namespace {

// Restores the built-in migration registry when the test ends.
struct StepGuard {
    ~StepGuard() { SchemaMigrator::setMigrationSteps({}); }
};

// Every table, index and view the V3 schema must contain (doc 03 section 4/6).
constexpr const char* kRequiredTables[] = {
    "document_meta", "sheets", "canvas_objects", "cell_styles", "cell_formats", "tables",
    "table_rows", "table_cols", "cells", "header_cells", "merged_ranges", "conditional_rules",
    "charts", "custom_functions", "sql_queries", "query_tables", "media_assets",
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

// Runs the ";"-separated statements of *sql* one after the other, so that a
// failed one is named in the report.
void runStatements(SqliteConnection& db, const std::string& sql)
{
    std::size_t start = 0;
    while (start < sql.size()) {
        const std::size_t end = sql.find(';', start);
        if (end == std::string::npos) {
            break;
        }
        std::string statement = sql.substr(start, end - start);
        start = end + 1;
        if (statement.find_first_not_of(" \t\r\n") == std::string::npos) {
            continue;
        }
        INFO(statement);
        REQUIRE_OK(db.exec(statement));
    }
}

// A file as version *version* of the format wrote it, before the caller adds
// the data: the state from before the format had a version, run through the
// format's own migration chain. The schema is then what that version really
// produced, not what the current one leaves behind when a step is undone. The
// chain backs the legacy file up; that backup goes, so that migrating the
// finished file backs up the file itself.
void makeFileVersion(SqliteConnection& db, const std::filesystem::path& file, int version)
{
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWriteCreate));
    REQUIRE_OK(db.exec("CREATE TABLE user_pref(key TEXT PRIMARY KEY, value TEXT)"));
    std::string log;
    REQUIRE_OK(SchemaMigrator::prepareTo(db, version, file.string(), &log));
    std::error_code ignored;
    std::filesystem::remove(file.string() + ".bak", ignored);
}

// A file as version 1 of the format wrote it (doc 03, before the formulas
// moved to the columns): one sheet, a table "预算" with a header row and two
// data rows, two columns. Three cells carry single-cell formulas.
void makeV1File(SqliteConnection& db, const std::filesystem::path& file)
{
    makeFileVersion(db, file, 1);
    runStatements(db,
        "INSERT INTO sheets(id, name, order_key, created_at, updated_at) VALUES (1, '概览', 0, 1, 1);"
        "INSERT INTO canvas_objects(id, sheet_id, obj_type, name) VALUES (10, 1, 'table', '预算');"
        "INSERT INTO tables(object_id) VALUES (10);"
        "INSERT INTO table_rows(id, table_id, order_key) VALUES (100, 10, 0), (101, 10, 65536), (102, 10, 131072);"
        "INSERT INTO table_cols(id, table_id, order_key) VALUES (200, 10, 0), (201, 10, 65536);"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, raw_text) VALUES (10, 100, 200, 2, '数量'), (10, 100, 201, 2, '小计');");
    runStatements(db, std::string(
        "INSERT INTO cells(table_id, row_id, col_id, value_type, formula_source, formula_ir_json, cached_type, cached_num)"
        " VALUES (10, 101, 200, 6, '10 * 4', '{\"version\":1}', 1, 40.0);"
        // A formula that never ran has no result to keep.
        "INSERT INTO cells(table_id, row_id, col_id, value_type, formula_source, cached_type)"
        " VALUES (10, 102, 200, 6, 'A2 + 1', 0);"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, num_value) VALUES (10, 102, 201, 1, 2.5);"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, formula_source, formula_ir_json, cached_type, error_code, error_message)"
        " VALUES (10, 101, 201, 6, '1 / 0', '{\"version\":1}', 7, ")
        + std::to_string(static_cast<int>(ErrorCode::DivByZero)) + ", 'division by zero');");
}

// A file as version 2 of the format wrote it (doc 03, before the header bands
// went): four tables on one sheet, each with another kind of header.
//   预算  the one header row every table was made with, and a formula column;
//   季度  three header rows — a title above a band of column names — and a
//        header column, with merged cells in each of them;
//   清单  no header row at all, two header columns;
//   空表  counts a header row but has no row to show for it.
void makeV2File(SqliteConnection& db, const std::filesystem::path& file)
{
    makeFileVersion(db, file, 2);
    runStatements(db, std::string(
        "INSERT INTO sheets(id, name, order_key, created_at, updated_at) VALUES (1, '概览', 0, 1, 1);"
        "INSERT INTO canvas_objects(id, sheet_id, obj_type, name) VALUES"
        " (10, 1, 'table', '预算'), (20, 1, 'table', '季度'), (30, 1, 'table', '清单'), (40, 1, 'table', '空表');"
        "INSERT INTO tables(object_id) VALUES (10), (20), (30), (40);"
        "UPDATE tables SET header_rows = 3, header_cols = 1 WHERE object_id = 20;"
        "UPDATE tables SET header_rows = 0, header_cols = 2, freeze_header_cols = 2 WHERE object_id = 30;"

        "INSERT INTO table_rows(id, table_id, order_key) VALUES (100, 10, 0), (101, 10, 65536), (102, 10, 131072);"
        "INSERT INTO table_cols(id, table_id, order_key) VALUES (200, 10, 0), (201, 10, 65536);"
        "UPDATE table_cols SET formula_source = '= 数量 * 4', formula_ir_json = '{\"version\":2}' WHERE id = 201;"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, raw_text) VALUES (10, 100, 200, 2, '数量'), (10, 100, 201, 2, '小计');"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, num_value) VALUES (10, 101, 200, 1, 10.0), (10, 102, 200, 1, 2.5);"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, cached_type, cached_num) VALUES (10, 101, 201, 6, 1, 40.0);"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, cached_type, error_code, error_message)"
        " VALUES (10, 102, 201, 6, 7, " + std::to_string(static_cast<int>(ErrorCode::DivByZero)) + ", 'division by zero');"

        "INSERT INTO table_rows(id, table_id, order_key) VALUES"
        " (300, 20, 0), (301, 20, 65536), (302, 20, 131072), (303, 20, 196608), (304, 20, 262144);"
        "INSERT INTO table_cols(id, table_id, order_key) VALUES (400, 20, 0), (401, 20, 65536), (402, 20, 131072);"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, raw_text) VALUES"
        " (20, 300, 400, 2, '2024'), (20, 300, 401, 2, '上半年'),"
        " (20, 301, 400, 2, '季度'), (20, 301, 401, 2, '收入'), (20, 301, 402, 2, '支出'),"
        " (20, 302, 400, 2, '项目'), (20, 302, 401, 2, 'Q1'), (20, 302, 402, 2, 'Q2'),"
        " (20, 303, 400, 2, '一月'), (20, 304, 400, 2, '二月');"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, num_value) VALUES"
        " (20, 303, 401, 1, 5.0), (20, 303, 402, 1, 3.0), (20, 304, 401, 1, 6.0), (20, 304, 402, 1, 4.0);"
        // 901: the title over the first two header rows. 902: the name cell
        // of the last header row, merged down over the first data row. 903: a
        // merge of two data rows. 904: a name of the last header row over two
        // columns.
        "INSERT INTO merged_ranges(id, table_id, start_row_id, start_col_id, end_row_id, end_col_id) VALUES"
        " (901, 20, 300, 400, 301, 400), (902, 20, 302, 400, 303, 400), (903, 20, 303, 401, 304, 401),"
        " (904, 20, 302, 401, 302, 402);"

        "INSERT INTO table_rows(id, table_id, order_key) VALUES (500, 30, 0), (501, 30, 65536);"
        "INSERT INTO table_cols(id, table_id, order_key) VALUES (600, 30, 0), (601, 30, 65536), (602, 30, 131072);"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, raw_text) VALUES"
        " (30, 500, 600, 2, '一月'), (30, 501, 600, 2, '二月');"
        "INSERT INTO cells(table_id, row_id, col_id, value_type, num_value) VALUES"
        " (30, 500, 601, 1, 5.0), (30, 500, 602, 1, 6.0), (30, 501, 601, 1, 7.0), (30, 501, 602, 1, 8.0);"

        "INSERT INTO table_cols(id, table_id, order_key) VALUES (700, 40, 0), (701, 40, 65536);"));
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

TEST_CASE("initialize creates the complete V3 schema", "[storage][migrator]")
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

    // One fixed header row per table (doc 03 section 4): nothing counts
    // header rows or columns any more, and the header cells are a table of
    // their own.
    CHECK(columnExists(db, "tables", "header_rows") == 0);
    CHECK(columnExists(db, "tables", "header_cols") == 0);
    CHECK(columnExists(db, "tables", "freeze_header_cols") == 0);
    CHECK(columnExists(db, "tables", "footer_rows") == 1);
    CHECK(columnExists(db, "header_cells", "col_title") == 0);
    CHECK(rowCount(db, "SELECT count(*) FROM pragma_table_info('v_cells_readable') WHERE name='col_title'") == 1);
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
        makeV1File(db, file);
        int version = 0;
        REQUIRE_OK(SchemaMigrator::userVersion(db, version));
        REQUIRE(version == 1);
        REQUIRE(columnExists(db, "tables", "header_rows") == 1);
        REQUIRE(rowCount(db, "SELECT count(*) FROM sqlite_master WHERE name='header_cells'") == 0);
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
    CHECK(version == 3);
    CHECK(log.find("migrate_v2_to_v3") != std::string::npos);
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
    // The header row stays where it was, and its two cells are the titles of
    // the columns now. The step is on record all the same: the table lost its
    // header column and its rows are numbered anew.
    CHECK(queryText(db, "SELECT value FROM document_meta WHERE key='migrated_table_header'").value_or("")
        == "{\"addedHeaders\":0,\"convertedRows\":0}");
    CHECK(rowCount(db, "SELECT count(*) FROM cells WHERE row_id = 100") == 0);
    CHECK(queryText(db, "SELECT raw_text FROM header_cells WHERE table_id = 10 AND col_id = 200").value_or("") == "数量");
    CHECK(queryText(db, "SELECT raw_text FROM header_cells WHERE table_id = 10 AND col_id = 201").value_or("") == "小计");
    CHECK(rowCount(db, "SELECT count(*) FROM v_cells_readable") == 4);
    CHECK(rowCount(db, "SELECT count(*) FROM v_cells_readable WHERE col_formula_source IS NOT NULL") == 0);
    CHECK(queryText(db, "SELECT col_title FROM v_cells_readable WHERE table_name = '预算' AND display_value = '2.5'")
        .value_or("") == "小计");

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

TEST_CASE("a version 1 file without formulas is migrated without the formula notice", "[storage][migrator]")
{
    TempDir dir("migrator-v1-plain");
    const std::filesystem::path file = dir.file("doc.ousia");
    {
        SqliteConnection db;
        makeV1File(db, file);
        REQUIRE_OK(db.exec("DELETE FROM cells WHERE value_type = 6"));
        db.close();
    }
    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string log;
    REQUIRE_OK(SchemaMigrator::prepare(db, file.string(), &log));
    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == 3);
    CHECK(rowCount(db, "SELECT count(*) FROM document_meta WHERE key='migrated_cell_formulas'") == 0);
    CHECK(queryText(db, "SELECT value FROM document_meta WHERE key='migrated_table_header'").value_or("")
        == "{\"addedHeaders\":0,\"convertedRows\":0}");
    db.close();
}

TEST_CASE("a version 2 file is migrated: every table gets its one fixed header row", "[storage][migrator]")
{
    TempDir dir("migrator-v2");
    const std::filesystem::path file = dir.file("doc.ousia");
    {
        SqliteConnection db;
        makeV2File(db, file);
        db.close();
    }

    SqliteConnection db;
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    std::string log;
    REQUIRE_OK(SchemaMigrator::prepare(db, file.string(), &log));
    CHECK(log.find("migrate_v2_to_v3") != std::string::npos);
    CHECK(log.find("backed up") != std::string::npos);

    int version = 0;
    REQUIRE_OK(SchemaMigrator::userVersion(db, version));
    CHECK(version == 3);
    for (const char* column : {"header_rows", "header_cols", "freeze_header_cols"}) {
        CHECK(columnExists(db, "tables", column) == 0);
    }
    requireSchemaObject(db, "header_cells", "table");
    requireSchemaObject(db, "v_cells_readable", "view");

    // Where a row sits in its table: 0 is the header row.
    const auto rowPos = [&](std::int64_t tableId, std::int64_t rowId) {
        return queryInt(db, ("SELECT count(*) FROM table_rows WHERE table_id = " + std::to_string(tableId)
            + " AND order_key < (SELECT order_key FROM table_rows WHERE id = " + std::to_string(rowId) + ")").c_str());
    };

    SECTION("a single header row keeps its place; its cells become the column titles")
    {
        CHECK(rowPos(10, 100) == 0);
        CHECK(rowPos(10, 102) == 2);
        CHECK(rowCount(db, "SELECT count(*) FROM cells WHERE row_id = 100") == 0);
        CHECK(rowCount(db, "SELECT count(*) FROM cells WHERE table_id = 10") == 4);
        CHECK(rowCount(db, "SELECT count(*) FROM header_cells WHERE table_id = 10") == 2);
        CHECK(queryText(db, "SELECT raw_text FROM header_cells WHERE table_id = 10 AND col_id = 200").value_or("") == "数量");
        CHECK(queryText(db, "SELECT raw_text FROM header_cells WHERE table_id = 10 AND col_id = 201").value_or("") == "小计");
        // The formula column and the results it cached are the data's, untouched.
        CHECK(queryText(db, "SELECT formula_source FROM table_cols WHERE id = 201").value_or("") == "= 数量 * 4");
        CHECK(queryInt(db, "SELECT value_type FROM cells WHERE row_id = 101 AND col_id = 201").value_or(-1) == 6);
        CHECK(queryReal(db, "SELECT cached_num FROM cells WHERE row_id = 101 AND col_id = 201").value_or(0) == 40.0);
    }

    SECTION("a header band: the row that named the columns goes to the top, the rows above it follow")
    {
        CHECK(rowPos(20, 302) == 0);
        CHECK(rowPos(20, 300) == 1);
        CHECK(rowPos(20, 301) == 2);
        CHECK(rowPos(20, 303) == 3);
        CHECK(rowPos(20, 304) == 4);
        CHECK(rowCount(db, "SELECT count(*) FROM table_rows WHERE table_id = 20") == 5);

        // The column names are header cells; the rows above them are data rows
        // and keep their cells — the header column's too: it is a column like
        // any other now.
        CHECK(rowCount(db, "SELECT count(*) FROM header_cells WHERE table_id = 20") == 3);
        CHECK(queryText(db, "SELECT raw_text FROM header_cells WHERE col_id = 401").value_or("") == "Q1");
        CHECK(queryText(db, "SELECT raw_text FROM header_cells WHERE col_id = 402").value_or("") == "Q2");
        CHECK(rowCount(db, "SELECT count(*) FROM cells WHERE row_id = 302") == 0);
        CHECK(rowCount(db, "SELECT count(*) FROM cells WHERE table_id = 20") == 11);
        CHECK(queryText(db, "SELECT raw_text FROM cells WHERE row_id = 300 AND col_id = 400").value_or("") == "2024");
        CHECK(queryText(db, "SELECT raw_text FROM cells WHERE row_id = 300 AND col_id = 401").value_or("") == "上半年");
        CHECK(queryReal(db, "SELECT num_value FROM cells WHERE row_id = 304 AND col_id = 402").value_or(0) == 4.0);

        // A merge that reaches out of the header row has no place and goes; a
        // merge inside the header row and merges of data rows stay.
        CHECK(rowCount(db, "SELECT count(*) FROM merged_ranges WHERE table_id = 20") == 3);
        CHECK(rowCount(db, "SELECT count(*) FROM merged_ranges WHERE id IN (901, 903, 904)") == 3);
        CHECK(rowCount(db, "SELECT count(*) FROM merged_ranges WHERE id = 902") == 0);
    }

    SECTION("a table without a header row gets an empty one above its rows")
    {
        const auto header = queryInt(db, "SELECT id FROM table_rows WHERE table_id = 30 ORDER BY order_key, id LIMIT 1");
        REQUIRE(header.has_value());
        CHECK(*header > 904); // past every id the document had
        CHECK(rowPos(30, 500) == 1);
        CHECK(rowPos(30, 501) == 2);
        CHECK(rowCount(db, "SELECT count(*) FROM cells WHERE table_id = 30") == 6);
        CHECK(rowCount(db, "SELECT count(*) FROM header_cells WHERE table_id = 30") == 0);
        CHECK(queryText(db, "SELECT raw_text FROM cells WHERE row_id = 500 AND col_id = 600").value_or("") == "一月");
    }

    SECTION("a table that counts a header row it has no row for gets one")
    {
        CHECK(rowCount(db, "SELECT count(*) FROM table_rows WHERE table_id = 40") == 1);
        CHECK(rowCount(db, "SELECT count(*) FROM cells WHERE table_id = 40") == 0);
        CHECK(rowCount(db, "SELECT count(*) FROM header_cells WHERE table_id = 40") == 0);
        // Two rows were added, and no two rows share an id.
        CHECK(rowCount(db, "SELECT count(*) FROM table_rows WHERE table_id IN (30, 40)") == 4);
        CHECK(rowCount(db, "SELECT count(DISTINCT id) FROM table_rows") == 12);
    }

    SECTION("what the migration changed is on record for the application to report")
    {
        CHECK(queryText(db, "SELECT value FROM document_meta WHERE key='migrated_table_header'").value_or("")
            == "{\"addedHeaders\":2,\"convertedRows\":2}");
        CHECK(rowCount(db, "SELECT count(*) FROM document_meta WHERE key='migrated_cell_formulas'") == 0);
    }

    // The view of the data never lists the header row, and names the column.
    CHECK(queryText(db, "SELECT col_title FROM v_cells_readable WHERE table_name = '季度' AND display_value = '6.0'")
        .value_or("") == "Q1");
    CHECK(rowCount(db, "SELECT count(*) FROM v_cells_readable WHERE display_value IN ('数量', '小计', 'Q1', 'Q2')") == 0);

    // The file as it was stays in the backup.
    {
        SqliteConnection backup;
        REQUIRE_OK(backup.open(dir.file("doc.ousia.bak"), SqliteConnection::OpenMode::ReadOnly));
        int oldVersion = 0;
        REQUIRE_OK(SchemaMigrator::userVersion(backup, oldVersion));
        CHECK(oldVersion == 2);
        CHECK(columnExists(backup, "tables", "header_rows") == 1);
        CHECK(rowCount(backup, "SELECT count(*) FROM sqlite_master WHERE name='header_cells'") == 0);
        CHECK(rowCount(backup, "SELECT count(*) FROM cells WHERE row_id = 302") == 3);
        CHECK(rowCount(backup, "SELECT count(*) FROM merged_ranges WHERE id = 902") == 1);
        backup.close();
    }
    db.close();

    // The application loads what the migration left: the header row first,
    // the rows that were above it right under it, the titles in their columns.
    core::DocumentModel model;
    SqliteDocumentRepository repository;
    REQUIRE_OK(repository.open(file, model));
    const auto* budget = model.objectById<core::Table>(10);
    const auto* quarters = model.objectById<core::Table>(20);
    const auto* list = model.objectById<core::Table>(30);
    const auto* empty = model.objectById<core::Table>(40);
    REQUIRE(budget != nullptr);
    REQUIRE(quarters != nullptr);
    REQUIRE(list != nullptr);
    REQUIRE(empty != nullptr);

    CHECK(budget->headerRows() == 1);
    CHECK(budget->rowPos(100) == 0);
    CHECK(budget->columnTitle(0) == "数量");
    CHECK(budget->columnTitle(1) == "小计");
    CHECK(budget->isFormulaColumn(1));
    CHECK(budget->rows[0].cells.empty());

    CHECK(quarters->rowCount() == 5);
    CHECK(quarters->rowIdAt(0) == 302);
    CHECK(quarters->rowIdAt(1) == 300);
    CHECK(quarters->rowIdAt(2) == 301);
    CHECK(quarters->rowPos(303) == 3);
    CHECK(quarters->rowPos(304) == 4);
    CHECK(quarters->columnTitle(0) == "项目");
    CHECK(quarters->columnByTitle("Q2") == 402);
    CHECK(quarters->isHeaderRow(302));
    CHECK(quarters->cell(300, 401) != nullptr);
    CHECK(quarters->valueAt(1, 1).text() == "上半年");
    CHECK(quarters->valueAt(4, 2).number() == 4.0);
    CHECK(quarters->mergedRanges.size() == 3);
    CHECK(quarters->mergedRanges[0].id == 901);
    CHECK(quarters->mergedRanges[1].id == 903);
    CHECK(quarters->mergedRanges[2].id == 904);

    CHECK(list->rowCount() == 3);
    CHECK(list->rowPos(500) == 1);
    CHECK(list->columnTitle(0) == "");
    CHECK(list->valueAt(1, 0).text() == "一月");
    CHECK(empty->rowCount() == 1);
    CHECK(empty->rowIdAt(0) != kInvalidId);

    // A row the user adds now gets an id of its own: the ones the migration
    // made are taken.
    const std::vector<EntityId> added = model.insertRows(40, 1, 2);
    REQUIRE(added.size() == 2);
    CHECK(added[0] > list->rowIdAt(0));
    CHECK(empty->rowCount() == 3);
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
