#pragma once

#include "core/util/Status.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

struct sqlite3;
struct sqlite3_stmt;

namespace ousia::storage {

// RAII wrapper over SQLite's C API (doc 03 section 1.2). One connection,
// prepared statements as owning handles, explicit transaction control.
class SqliteConnection;

// Owning wrapper around sqlite3_stmt*.
class Statement {
public:
    Statement() = default;
    ~Statement();

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    Statement(Statement&& other) noexcept;
    Statement& operator=(Statement&& other) noexcept;

    bool isValid() const { return stmt_ != nullptr; }
    explicit operator bool() const { return isValid(); }

    // Parameters are 1-based. Text is bound as UTF-8, blobs as raw bytes.
    Statement& bind(int index, std::nullptr_t);
    Statement& bind(int index, std::int64_t value);
    Statement& bind(int index, int value);
    Statement& bind(int index, double value);
    Statement& bind(int index, std::string_view text);
    Statement& bind(int index, const void* data, std::size_t size);

    // True while a row is available, false when the statement is done.
    // *error receives the message when stepping fails.
    bool step(std::string* error = nullptr);
    // Rewinds for another round of execution (bindings are kept).
    void reset();

    // 0-based column access, valid after a successful step().
    bool isNull(int column) const;
    std::int64_t int64(int column) const;
    double real(int column) const;
    std::string text(int column) const;
    // Valid until the next step()/reset().
    std::string_view textView(int column) const;
    std::string blob(int column) const;
    // SQLITE_INTEGER / SQLITE_FLOAT / SQLITE_TEXT / SQLITE_BLOB / SQLITE_NULL.
    int type(int column) const;
    // Position of a result column, -1 when unknown.
    int columnIndex(std::string_view name) const;

private:
    friend class SqliteConnection;
    explicit Statement(sqlite3_stmt* stmt);

    sqlite3_stmt* stmt_ = nullptr;
};

class SqliteConnection {
public:
    enum class OpenMode { ReadOnly, ReadWrite, ReadWriteCreate };

    SqliteConnection() = default;
    ~SqliteConnection();

    SqliteConnection(const SqliteConnection&) = delete;
    SqliteConnection& operator=(const SqliteConnection&) = delete;
    SqliteConnection(SqliteConnection&& other) noexcept;
    SqliteConnection& operator=(SqliteConnection&& other) noexcept;

    // Opens the database and applies the runtime PRAGMA strategy (foreign
    // keys, WAL, synchronous NORMAL, temp store, cache size, busy timeout).
    // WAL is skipped for read-only connections.
    core::Status open(const std::filesystem::path& path, OpenMode mode);
    // Rolls back an open transaction and closes.
    void close();

    bool isOpen() const { return db_ != nullptr; }
    sqlite3* handle() const { return db_; }
    std::filesystem::path path() const;

    // Executes a statement that returns no rows.
    core::Status exec(std::string_view sql);
    // Invalid statement plus *error when the SQL does not compile.
    Statement prepare(std::string_view sql, std::string* error = nullptr) const;

    core::Status beginImmediate();
    core::Status commit();
    core::Status rollback();
    bool inTransaction() const;

    std::int64_t lastInsertRowId() const;
    // Rows changed by the most recent statement.
    int changes() const;

    // SQLITE_CHECKPOINT_PASSIVE, TRUNCATE, ... as sqlite3_wal_checkpoint_v2.
    core::Status walCheckpoint(int mode);
    core::Status walCheckpointPassive() { return walCheckpoint(0); }
    core::Status walCheckpointTruncate() { return walCheckpoint(1); }

    // Latest error text of this connection.
    std::string lastError() const;

private:
    sqlite3* db_ = nullptr;
};

// Scoped transaction: BEGIN IMMEDIATE on construction, COMMIT on success()
// or destruction, ROLLBACK on failure().
class Transaction {
public:
    enum class Mode { Immediate, Deferred };

    explicit Transaction(SqliteConnection& db, Mode mode = Mode::Immediate);
    ~Transaction();

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    core::Status commit();
    core::Status rollback();
    bool active() const { return active_; }

private:
    SqliteConnection& db_;
    bool active_ = false;
};

} // namespace ousia::storage
