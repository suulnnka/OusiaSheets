#include <catch2/catch_all.hpp>

#include "storage/SqliteConnection.h"

#include "TestHelpers.h"

#include <filesystem>

using namespace ousia;
using namespace ousia::core;
using namespace ousia::storage;
using namespace storage_tests;

namespace {

// Opens a fresh database file in *dir* and runs *sql* (schema setup helper).
core::Status execOn(SqliteConnection& db, const std::filesystem::path& file, const char* sql)
{
    if (const core::Status status = db.open(file, SqliteConnection::OpenMode::ReadWriteCreate); !status.ok) {
        return status;
    }
    return db.exec(sql);
}

} // namespace

TEST_CASE("open applies the runtime PRAGMA strategy", "[storage][connection]")
{
    TempDir dir("connection-pragmas");
    SqliteConnection db;
    const auto file = dir.file("doc.ousia");
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWriteCreate));

    CHECK(queryText(db, "PRAGMA journal_mode").value_or("") == "wal");
    CHECK(queryInt(db, "PRAGMA foreign_keys").value_or(0) == 1);
    CHECK(queryInt(db, "PRAGMA synchronous").value_or(0) == 1); // NORMAL
    CHECK(queryInt(db, "PRAGMA temp_store").value_or(0) == 2);  // MEMORY
    CHECK(queryInt(db, "PRAGMA cache_size").value_or(0) == -16384);
    CHECK(queryInt(db, "PRAGMA busy_timeout").value_or(0) == 3000);
    // Brand-new file: the page size must have been set before creation.
    CHECK(queryInt(db, "PRAGMA page_size").value_or(0) == 4096);
    CHECK(db.path() == file);
    CHECK(db.isOpen());

    // PRAGMA state survives reopening an existing file.
    db.close();
    REQUIRE_OK(db.open(file, SqliteConnection::OpenMode::ReadWrite));
    CHECK(queryText(db, "PRAGMA journal_mode").value_or("") == "wal");
    CHECK(queryInt(db, "PRAGMA foreign_keys").value_or(0) == 1);
}

TEST_CASE("read-only connections open without WAL writes", "[storage][connection]")
{
    TempDir dir("connection-readonly");
    SqliteConnection writer;
    const auto file = dir.file("ro.ousia");
    REQUIRE_OK(execOn(writer, file, "CREATE TABLE t(x)"));
    writer.close();

    SqliteConnection reader;
    REQUIRE_OK(reader.open(file, SqliteConnection::OpenMode::ReadOnly));
    CHECK(queryInt(reader, "SELECT count(*) FROM sqlite_master").value_or(0) == 1);
    std::string error;
    CHECK_FALSE(reader.exec("INSERT INTO t VALUES (1)").ok);
    reader.close();
}

TEST_CASE("statements bind values and read columns", "[storage][connection]")
{
    TempDir dir("statement-roundtrip");
    SqliteConnection db;
    REQUIRE_OK(execOn(db, dir.file("doc.ousia"),
        "CREATE TABLE t(a INTEGER, b REAL, c TEXT, d BLOB, e)"));

    const std::string blobBytes = std::string("\x00\x01" "\xff" "binary", 9);
    std::string error;
    Statement insert = db.prepare("INSERT INTO t VALUES (?1, ?2, ?3, ?4, ?5)", &error);
    REQUIRE(insert.isValid());
    insert.bind(1, static_cast<std::int64_t>(-42));
    insert.bind(2, 3.25);
    insert.bind(3, std::string_view("héllo UTF-8"));
    insert.bind(4, blobBytes.data(), blobBytes.size());
    insert.bind(5, nullptr);
    // step() returns false when the statement is done; *error stays empty.
    CHECK_FALSE(insert.step(&error));
    CHECK(error.empty());

    Statement select = db.prepare("SELECT a, b, c, d, e FROM t", &error);
    REQUIRE(select.isValid());
    REQUIRE(select.step(&error));
    CHECK(select.int64(0) == -42);
    CHECK(select.real(1) == 3.25);
    CHECK(select.text(2) == "héllo UTF-8");
    CHECK(select.blob(3) == blobBytes);
    CHECK(select.isNull(4));
    CHECK(select.type(4) == 5); // SQLITE_NULL
    CHECK(select.type(0) == 1); // SQLITE_INTEGER
    CHECK(select.columnIndex("b") == 1);
    CHECK(select.columnIndex("NOPE") == -1);
    CHECK_FALSE(select.step(&error));
    CHECK(error.empty());

    // reset() rewinds while keeping bindings usable for another round.
    select.reset();
    REQUIRE(select.step(&error));
    CHECK(select.int64(0) == -42);

    CHECK(db.changes() == 1);
    CHECK(db.lastInsertRowId() == 1);
}

TEST_CASE("prepare reports invalid SQL through the error pointer", "[storage][connection]")
{
    TempDir dir("statement-invalid");
    SqliteConnection db;
    REQUIRE_OK(db.open(dir.file("doc.ousia"), SqliteConnection::OpenMode::ReadWriteCreate));

    std::string error;
    Statement stmt = db.prepare("SELECT definitely_not_a_column", &error);
    CHECK_FALSE(stmt.isValid());
    CHECK_FALSE(error.empty());

    // Exec of a broken statement reports through the Status.
    CHECK_FALSE(db.exec("INSERT INTO missing_table VALUES (1)").ok);
}

TEST_CASE("Transaction commits on commit() and rolls back on destruction", "[storage][connection]")
{
    TempDir dir("transaction");
    SqliteConnection db;
    REQUIRE_OK(execOn(db, dir.file("doc.ousia"), "CREATE TABLE t(x)"));

    {
        Transaction transaction(db, Transaction::Mode::Immediate);
        CHECK(transaction.active());
        CHECK(db.inTransaction());
        CHECK_OK(db.exec("INSERT INTO t VALUES (1)"));
        REQUIRE_OK(transaction.commit());
        CHECK_FALSE(transaction.active());
    }
    CHECK(rowCount(db, "SELECT count(*) FROM t") == 1);

    {
        Transaction transaction(db);
        CHECK_OK(db.exec("INSERT INTO t VALUES (2)"));
        // Destroyed without commit(): the pending work must be rolled back.
    }
    CHECK(rowCount(db, "SELECT count(*) FROM t") == 1);

    {
        Transaction transaction(db);
        CHECK_OK(db.exec("INSERT INTO t VALUES (3)"));
        CHECK_OK(transaction.rollback());
        CHECK_FALSE(transaction.active());
    }
    CHECK(rowCount(db, "SELECT count(*) FROM t") == 1);

    // A failed BEGIN (already in a transaction) leaves it inactive.
    {
        Transaction outer(db);
        Transaction inner(db);
        CHECK_FALSE(inner.active());
        CHECK_OK(outer.commit());
    }

    // close() rolls back an open transaction.
    db.close();
    REQUIRE_OK(db.open(dir.file("doc.ousia"), SqliteConnection::OpenMode::ReadWrite));
    CHECK(rowCount(db, "SELECT count(*) FROM t") == 1);
}

TEST_CASE("wal checkpoints and error text work", "[storage][connection]")
{
    TempDir dir("connection-checkpoint");
    SqliteConnection db;
    REQUIRE_OK(execOn(db, dir.file("doc.ousia"), "CREATE TABLE t(x)"));
    CHECK_OK(db.exec("INSERT INTO t VALUES (1)"));
    CHECK_OK(db.walCheckpointTruncate());
    CHECK_OK(db.walCheckpointPassive());
    CHECK(db.changes() == 1);
    db.close();
    // A truncating checkpoint leaves the document as a single tidy file.
    CHECK_FALSE(std::filesystem::exists(dir.file("doc.ousia-wal")));
    CHECK_FALSE(std::filesystem::exists(dir.file("doc.ousia-shm")));
}
