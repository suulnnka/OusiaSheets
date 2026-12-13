#include "storage/SqliteConnection.h"

#include <sqlite3.h>

#include <cstdint>
#include <utility>

namespace ousia::storage {

namespace {

// Runtime connection strategy of doc 03 section 1.2. Executed in this order
// after every open; page_size is only meaningful while the file is still empty
// and therefore handled separately in open().
constexpr const char* kConnectionPragmas[] = {
    "PRAGMA foreign_keys = ON",
    "PRAGMA synchronous = NORMAL",
    "PRAGMA temp_store = MEMORY",
    "PRAGMA cache_size = -16384",
    "PRAGMA busy_timeout = 3000",
};

int openFlags(SqliteConnection::OpenMode mode)
{
    switch (mode) {
    case SqliteConnection::OpenMode::ReadOnly: return SQLITE_OPEN_READONLY;
    case SqliteConnection::OpenMode::ReadWrite: return SQLITE_OPEN_READWRITE;
    case SqliteConnection::OpenMode::ReadWriteCreate: return SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    }
    return SQLITE_OPEN_READWRITE;
}

bool asciiEquals(const char* a, const char* b)
{
    while (*a != '\0' && *b != '\0') {
        char left = *a;
        char right = *b;
        if (left >= 'A' && left <= 'Z') {
            left = static_cast<char>(left - 'A' + 'a');
        }
        if (right >= 'A' && right <= 'Z') {
            right = static_cast<char>(right - 'A' + 'a');
        }
        if (left != right) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

} // namespace

// ---- Statement ---------------------------------------------------------------------------

Statement::Statement(sqlite3_stmt* stmt) : stmt_(stmt)
{
}

Statement::~Statement()
{
    if (stmt_ != nullptr) {
        sqlite3_finalize(stmt_);
    }
}

Statement::Statement(Statement&& other) noexcept : stmt_(other.stmt_)
{
    other.stmt_ = nullptr;
}

Statement& Statement::operator=(Statement&& other) noexcept
{
    if (this != &other) {
        if (stmt_ != nullptr) {
            sqlite3_finalize(stmt_);
        }
        stmt_ = other.stmt_;
        other.stmt_ = nullptr;
    }
    return *this;
}

Statement& Statement::bind(int index, std::nullptr_t)
{
    sqlite3_bind_null(stmt_, index);
    return *this;
}

Statement& Statement::bind(int index, std::int64_t value)
{
    sqlite3_bind_int64(stmt_, index, value);
    return *this;
}

Statement& Statement::bind(int index, int value)
{
    sqlite3_bind_int64(stmt_, index, value);
    return *this;
}

Statement& Statement::bind(int index, double value)
{
    sqlite3_bind_double(stmt_, index, value);
    return *this;
}

Statement& Statement::bind(int index, std::string_view text)
{
    // SQLITE_TRANSIENT: SQLite copies the bytes, so caller-owned buffers
    // (including reused bind scratch) stay safe until step().
    sqlite3_bind_text64(stmt_, index, text.data(), static_cast<sqlite3_uint64>(text.size()),
        SQLITE_TRANSIENT, SQLITE_UTF8);
    return *this;
}

Statement& Statement::bind(int index, const void* data, std::size_t size)
{
    sqlite3_bind_blob64(stmt_, index, data, static_cast<sqlite3_uint64>(size), SQLITE_TRANSIENT);
    return *this;
}

bool Statement::step(std::string* error)
{
    if (stmt_ == nullptr) {
        if (error != nullptr) {
            *error = "statement is not valid";
        }
        return false;
    }
    const int rc = sqlite3_step(stmt_);
    if (rc == SQLITE_ROW) {
        return true;
    }
    if (rc == SQLITE_DONE) {
        return false;
    }
    if (error != nullptr) {
        *error = sqlite3_errmsg(sqlite3_db_handle(stmt_));
    }
    return false;
}

void Statement::reset()
{
    if (stmt_ != nullptr) {
        sqlite3_reset(stmt_);
    }
}

bool Statement::isNull(int column) const
{
    return sqlite3_column_type(stmt_, column) == SQLITE_NULL;
}

std::int64_t Statement::int64(int column) const
{
    return sqlite3_column_int64(stmt_, column);
}

double Statement::real(int column) const
{
    return sqlite3_column_double(stmt_, column);
}

std::string Statement::text(int column) const
{
    const auto* data = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, column));
    const int size = sqlite3_column_bytes(stmt_, column);
    return data != nullptr ? std::string(data, static_cast<std::size_t>(size)) : std::string();
}

std::string_view Statement::textView(int column) const
{
    const auto* data = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, column));
    const int size = sqlite3_column_bytes(stmt_, column);
    return data != nullptr ? std::string_view(data, static_cast<std::size_t>(size)) : std::string_view();
}

std::string Statement::blob(int column) const
{
    const auto* data = static_cast<const char*>(sqlite3_column_blob(stmt_, column));
    const int size = sqlite3_column_bytes(stmt_, column);
    return data != nullptr && size > 0 ? std::string(data, static_cast<std::size_t>(size)) : std::string();
}

int Statement::type(int column) const
{
    return sqlite3_column_type(stmt_, column);
}

int Statement::columnIndex(std::string_view name) const
{
    const int count = sqlite3_column_count(stmt_);
    for (int i = 0; i < count; ++i) {
        const char* column = sqlite3_column_name(stmt_, i);
        if (column != nullptr && asciiEquals(column, name.data())) {
            return i;
        }
    }
    return -1;
}

// ---- SqliteConnection --------------------------------------------------------------------

SqliteConnection::~SqliteConnection()
{
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
    }
}

SqliteConnection::SqliteConnection(SqliteConnection&& other) noexcept : db_(other.db_)
{
    other.db_ = nullptr;
}

SqliteConnection& SqliteConnection::operator=(SqliteConnection&& other) noexcept
{
    if (this != &other) {
        if (db_ != nullptr) {
            sqlite3_close_v2(db_);
        }
        db_ = other.db_;
        other.db_ = nullptr;
    }
    return *this;
}

core::Status SqliteConnection::open(const std::filesystem::path& path, OpenMode mode)
{
    if (db_ != nullptr) {
        return core::Status::failure("open", "connection is already open");
    }
    // A brand-new file may still choose its page size; once a table exists the
    // pragma is a no-op, so this must happen before anything is created.
    const bool brandNew = mode != OpenMode::ReadOnly && !std::filesystem::exists(path);

    const int flags = openFlags(mode);
    const int rc = sqlite3_open_v2(path.string().c_str(), &db_, flags, nullptr);
    if (rc != SQLITE_OK) {
        const std::string message = db_ != nullptr ? sqlite3_errmsg(db_) : sqlite3_errstr(rc);
        if (db_ != nullptr) {
            sqlite3_close_v2(db_);
            db_ = nullptr;
        }
        return core::Status::failure("open " + path.string(), message);
    }

    if (brandNew) {
        if (const core::Status status = exec("PRAGMA page_size = 4096"); !status.ok) {
            close();
            return status;
        }
    }
    if (mode != OpenMode::ReadOnly) {
        if (const core::Status status = exec("PRAGMA journal_mode = WAL"); !status.ok) {
            close();
            return status;
        }
    }
    for (const char* pragma : kConnectionPragmas) {
        if (const core::Status status = exec(pragma); !status.ok) {
            close();
            return status;
        }
    }
    return core::Status::success();
}

void SqliteConnection::close()
{
    if (db_ == nullptr) {
        return;
    }
    if (inTransaction()) {
        rollback(); // never leave a lock behind
    }
    sqlite3_close_v2(db_);
    db_ = nullptr;
}

std::filesystem::path SqliteConnection::path() const
{
    if (db_ == nullptr) {
        return {};
    }
    return std::filesystem::path(sqlite3_db_filename(db_, "main"));
}

core::Status SqliteConnection::exec(std::string_view sql)
{
    if (db_ == nullptr) {
        return core::Status::failure("exec", "connection is not open");
    }
    char* message = nullptr;
    const int rc = sqlite3_exec(db_, std::string(sql).c_str(), nullptr, nullptr, &message);
    core::Status status = core::Status::success();
    if (rc != SQLITE_OK) {
        status = core::Status::failure(message != nullptr ? message : sqlite3_errmsg(db_));
    }
    sqlite3_free(message);
    return status;
}

Statement SqliteConnection::prepare(std::string_view sql, std::string* error) const
{
    if (db_ == nullptr) {
        if (error != nullptr) {
            *error = "connection is not open";
        }
        return Statement(nullptr);
    }
    sqlite3_stmt* stmt = nullptr;
    const int rc = sqlite3_prepare_v2(db_, std::string(sql).c_str(),
        static_cast<int>(sql.size()) + 1, &stmt, nullptr);
    if (rc != SQLITE_OK) {
        if (error != nullptr) {
            *error = sqlite3_errmsg(db_);
        }
        return Statement(nullptr);
    }
    return Statement(stmt);
}

core::Status SqliteConnection::beginImmediate()
{
    return exec("BEGIN IMMEDIATE");
}

core::Status SqliteConnection::commit()
{
    return exec("COMMIT");
}

core::Status SqliteConnection::rollback()
{
    return exec("ROLLBACK");
}

bool SqliteConnection::inTransaction() const
{
    return db_ != nullptr && !sqlite3_get_autocommit(db_);
}

std::int64_t SqliteConnection::lastInsertRowId() const
{
    return db_ != nullptr ? sqlite3_last_insert_rowid(db_) : 0;
}

int SqliteConnection::changes() const
{
    if (db_ == nullptr) {
        return 0;
    }
    const sqlite3_int64 count = sqlite3_changes64(db_);
    return count > static_cast<sqlite3_int64>(INT32_MAX) ? INT32_MAX : static_cast<int>(count);
}

core::Status SqliteConnection::walCheckpoint(int mode)
{
    if (db_ == nullptr) {
        return core::Status::failure("wal_checkpoint", "connection is not open");
    }
    const int rc = sqlite3_wal_checkpoint_v2(db_, "main", mode, nullptr, nullptr);
    if (rc != SQLITE_OK) {
        return core::Status::failure("wal_checkpoint", sqlite3_errmsg(db_));
    }
    return core::Status::success();
}

std::string SqliteConnection::lastError() const
{
    return db_ != nullptr ? std::string(sqlite3_errmsg(db_)) : std::string();
}

// ---- Transaction --------------------------------------------------------------------------

Transaction::Transaction(SqliteConnection& db, Mode mode) : db_(db)
{
    const core::Status status = mode == Mode::Immediate ? db_.beginImmediate() : db_.exec("BEGIN");
    active_ = status.ok;
}

Transaction::~Transaction()
{
    if (active_) {
        db_.rollback();
    }
}

core::Status Transaction::commit()
{
    if (!active_) {
        return core::Status::failure("commit", "transaction is not active");
    }
    const core::Status status = db_.commit();
    // A failed COMMIT (e.g. SQLITE_BUSY) leaves the transaction open so the
    // destructor still rolls back; a successful one ends it.
    active_ = !status.ok;
    return status;
}

core::Status Transaction::rollback()
{
    if (!active_) {
        return core::Status::failure("rollback", "transaction is not active");
    }
    const core::Status status = db_.rollback();
    active_ = false;
    return status;
}

} // namespace ousia::storage
