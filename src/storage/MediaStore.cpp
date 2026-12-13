#include "storage/MediaStore.h"

#include "core/crypto/Sha256.h"

#include <string>
#include <unordered_set>

namespace ousia::storage {

namespace {

constexpr const char* kInsertAsset =
    "INSERT INTO media_assets(sha256, mime_type, byte_size, width, height, data) "
    "VALUES(?1, ?2, ?3, ?4, ?5, ?6)";

} // namespace

core::Status MediaStore::put(std::string_view mimeType, std::string_view bytes, std::int32_t width,
    std::int32_t height, std::string& sha256)
{
    // The content hash is the primary key: storing the same bytes twice is a
    // no-op and every copy of the picture shares one asset row.
    sha256 = core::Sha256::hex(bytes);
    if (contains(sha256)) {
        return core::Status::success();
    }
    std::string error;
    Statement stmt = db_.prepare(kInsertAsset, &error);
    if (!stmt.isValid()) {
        return core::Status::failure("media put", error);
    }
    stmt.bind(1, sha256);
    stmt.bind(2, mimeType);
    stmt.bind(3, static_cast<std::int64_t>(bytes.size()));
    stmt.bind(4, width);
    stmt.bind(5, height);
    stmt.bind(6, bytes.data(), bytes.size());
    if (!stmt.step(&error) && !error.empty()) {
        return core::Status::failure("media put", error);
    }
    return core::Status::success();
}

core::Status MediaStore::get(const std::string& sha256, Asset& asset) const
{
    static constexpr const char* kSql =
        "SELECT mime_type, byte_size, width, height, data FROM media_assets WHERE sha256 = ?1";
    std::string error;
    Statement stmt = db_.prepare(kSql, &error);
    if (!stmt.isValid()) {
        return core::Status::failure("media get", error);
    }
    stmt.bind(1, sha256);
    if (!stmt.step(&error)) {
        if (!error.empty()) {
            return core::Status::failure("media get", error);
        }
        return core::Status::failure("media get", "unknown media asset " + sha256);
    }
    asset.mimeType = stmt.text(0);
    asset.width = static_cast<std::int32_t>(stmt.int64(2));
    asset.height = static_cast<std::int32_t>(stmt.int64(3));
    asset.data = stmt.blob(4);
    return core::Status::success();
}

bool MediaStore::contains(const std::string& sha256) const
{
    static constexpr const char* kSql = "SELECT 1 FROM media_assets WHERE sha256 = ?1";
    std::string error;
    Statement stmt = db_.prepare(kSql, &error);
    if (!stmt.isValid()) {
        return false;
    }
    stmt.bind(1, sha256);
    return stmt.step(&error);
}

core::Status MediaStore::collectGarbage(const std::vector<std::string>& liveHashes, std::size_t& removed)
{
    static constexpr const char* kSelectAll = "SELECT sha256 FROM media_assets";
    static constexpr const char* kDeleteOne = "DELETE FROM media_assets WHERE sha256 = ?1";
    removed = 0;

    // The asset table is not referenced by foreign keys (images carry their
    // hash in payload_json), so the live set is decided here. Scanning the
    // table keeps the statement count independent of the live-list size.
    std::unordered_set<std::string> live(liveHashes.begin(), liveHashes.end());
    std::vector<std::string> stale;
    std::string error;
    Statement scan = db_.prepare(kSelectAll, &error);
    if (!scan.isValid()) {
        return core::Status::failure("media garbage collection", error);
    }
    while (scan.step(&error)) {
        const std::string hash = scan.text(0);
        if (live.find(hash) == live.end()) {
            stale.push_back(std::move(hash));
        }
    }
    if (!error.empty()) {
        return core::Status::failure("media garbage collection", error);
    }

    if (!stale.empty()) {
        Statement del = db_.prepare(kDeleteOne, &error);
        if (!del.isValid()) {
            return core::Status::failure("media garbage collection", error);
        }
        for (const std::string& hash : stale) {
            del.bind(1, hash);
            if (!del.step(&error) && !error.empty()) {
                return core::Status::failure("media garbage collection", error);
            }
            del.reset();
            ++removed;
        }
    }
    return core::Status::success();
}

std::size_t MediaStore::count() const
{
    static constexpr const char* kSql = "SELECT count(*) FROM media_assets";
    std::string error;
    Statement stmt = db_.prepare(kSql, &error);
    if (!stmt.isValid()) {
        return 0;
    }
    if (!stmt.step(&error) && !error.empty()) {
        return 0;
    }
    return static_cast<std::size_t>(stmt.int64(0));
}

} // namespace ousia::storage
