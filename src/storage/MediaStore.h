#pragma once

#include "core/util/Status.h"
#include "storage/SqliteConnection.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ousia::storage {

// media_assets: embedded pictures deduplicated by content hash (doc 03
// section 4, table 11).
class MediaStore {
public:
    explicit MediaStore(SqliteConnection& db) : db_(db) {}

    // Stores *bytes* under their SHA-256. An asset with the same hash is not
    // stored twice. Returns the hash in *sha256.
    core::Status put(std::string_view mimeType, std::string_view bytes, std::int32_t width,
        std::int32_t height, std::string& sha256);

    struct Asset {
        std::string mimeType;
        std::string data;
        std::int32_t width = 0;
        std::int32_t height = 0;
    };
    // Fails when the hash is unknown.
    core::Status get(const std::string& sha256, Asset& asset) const;
    bool contains(const std::string& sha256) const;

    // Removes every asset whose hash is not in *liveHashes*; returns the count.
    core::Status collectGarbage(const std::vector<std::string>& liveHashes, std::size_t& removed);
    std::size_t count() const;

private:
    SqliteConnection& db_;
};

} // namespace ousia::storage
