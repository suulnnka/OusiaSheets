#pragma once

// Shared helpers for the ousia_storage test suite: a fresh per-test temporary
// directory, Status assertions and tiny SQL query conveniences.

#include "core/util/Status.h"
#include "storage/SqliteConnection.h"

#include <catch2/catch_all.hpp>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <unistd.h>

namespace storage_tests {

// Asserts success and shows the message on failure. The expression is
// evaluated exactly once.
#define REQUIRE_OK(status) \
    do { \
        const core::Status ousiaRequireStatus = (status); \
        INFO(ousiaRequireStatus.message); \
        REQUIRE(ousiaRequireStatus.ok); \
    } while (false)

#define CHECK_OK(status) \
    do { \
        const core::Status ousiaCheckStatus = (status); \
        INFO(ousiaCheckStatus.message); \
        CHECK(ousiaCheckStatus.ok); \
    } while (false)

// A fresh temporary directory per test, removed on scope exit.
class TempDir {
public:
    explicit TempDir(std::string name)
    {
        path_ = "/tmp/ousia-tests-" + std::to_string(static_cast<long>(::getpid())) + "/" + name;
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
        std::filesystem::create_directories(path_, ignored);
    }

    ~TempDir()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::filesystem::path& path() const { return path_; }
    std::filesystem::path file(const std::string& name) const { return path_ / name; }

private:
    std::filesystem::path path_;
};

// Milliseconds elapsed since *start*.
inline double elapsedMs(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// Single-value query helpers for asserting database rows directly.
inline std::optional<std::string> queryText(ousia::storage::SqliteConnection& db, const char* sql)
{
    std::string error;
    ousia::storage::Statement stmt = db.prepare(sql, &error);
    if (!stmt.isValid() || !stmt.step(&error)) {
        return std::nullopt;
    }
    return stmt.isNull(0) ? std::nullopt : std::optional<std::string>(stmt.text(0));
}

inline std::optional<std::int64_t> queryInt(ousia::storage::SqliteConnection& db, const char* sql)
{
    std::string error;
    ousia::storage::Statement stmt = db.prepare(sql, &error);
    if (!stmt.isValid() || !stmt.step(&error)) {
        return std::nullopt;
    }
    return stmt.isNull(0) ? std::nullopt : std::optional<std::int64_t>(stmt.int64(0));
}

inline std::optional<double> queryReal(ousia::storage::SqliteConnection& db, const char* sql)
{
    std::string error;
    ousia::storage::Statement stmt = db.prepare(sql, &error);
    if (!stmt.isValid() || !stmt.step(&error)) {
        return std::nullopt;
    }
    return stmt.isNull(0) ? std::nullopt : std::optional<double>(stmt.real(0));
}

// Number of rows produced by *sql*.
inline std::int64_t rowCount(ousia::storage::SqliteConnection& db, const char* sql)
{
    const std::optional<std::int64_t> count = queryInt(db, sql);
    return count.value_or(0);
}

// Reads a file's bytes (for "the file was untouched" assertions).
inline std::string readFileBytes(const std::filesystem::path& path)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        return {};
    }
    std::string bytes(static_cast<std::size_t>(size), '\0');
    FILE* file = std::fopen(path.string().c_str(), "rb");
    if (file == nullptr) {
        return {};
    }
    const std::size_t read = std::fread(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
    bytes.resize(read);
    return bytes;
}

} // namespace storage_tests
