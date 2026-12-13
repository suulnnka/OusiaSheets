#include <catch2/catch_all.hpp>

#include "core/crypto/Sha256.h"
#include "storage/MediaStore.h"
#include "storage/SchemaMigrator.h"

#include "TestHelpers.h"

#include <string>

using namespace ousia;
using namespace ousia::core;
using namespace ousia::storage;
using namespace storage_tests;

TEST_CASE("MediaStore stores and retrieves assets by content hash", "[storage][media]")
{
    TempDir dir("media-put-get");
    SqliteConnection db;
    REQUIRE_OK(db.open(dir.file("doc.ousia"), SqliteConnection::OpenMode::ReadWriteCreate));
    REQUIRE_OK(SchemaMigrator::initialize(db));
    MediaStore media(db);

    const std::string bytes = std::string("\x89PNG\r\n\x1a\nbinary\x00payload", 20);
    std::string sha256;
    REQUIRE_OK(media.put("image/png", bytes, 64, 48, sha256));
    CHECK(sha256 == core::Sha256::hex(bytes));
    CHECK(media.contains(sha256));
    CHECK(media.count() == 1);

    MediaStore::Asset asset;
    REQUIRE_OK(media.get(sha256, asset));
    CHECK(asset.mimeType == "image/png");
    CHECK(asset.data == bytes);
    CHECK(asset.width == 64);
    CHECK(asset.height == 48);

    MediaStore::Asset missing;
    CHECK_FALSE(media.get("deadbeef", missing).ok);
    CHECK_FALSE(media.contains("deadbeef"));
}

TEST_CASE("MediaStore does not store an identical asset twice", "[storage][media]")
{
    TempDir dir("media-dedup");
    SqliteConnection db;
    REQUIRE_OK(db.open(dir.file("doc.ousia"), SqliteConnection::OpenMode::ReadWriteCreate));
    REQUIRE_OK(SchemaMigrator::initialize(db));
    MediaStore media(db);

    const std::string bytes = "identical bytes";
    std::string first;
    std::string second;
    REQUIRE_OK(media.put("image/png", bytes, 10, 10, first));
    REQUIRE_OK(media.put("image/png", bytes, 10, 10, second));
    CHECK(first == second);
    CHECK(media.count() == 1);

    // Different bytes hash to a different asset even when metadata matches.
    std::string third;
    REQUIRE_OK(media.put("image/png", bytes + "!", 10, 10, third));
    CHECK(third != first);
    CHECK(media.count() == 2);
}

TEST_CASE("MediaStore garbage collection keeps live assets", "[storage][media]")
{
    TempDir dir("media-garbage");
    SqliteConnection db;
    REQUIRE_OK(db.open(dir.file("doc.ousia"), SqliteConnection::OpenMode::ReadWriteCreate));
    REQUIRE_OK(SchemaMigrator::initialize(db));
    MediaStore media(db);

    std::string keepHash;
    std::string dropHash;
    std::string moreHash;
    REQUIRE_OK(media.put("image/jpeg", "live asset", 1, 1, keepHash));
    REQUIRE_OK(media.put("image/jpeg", "stale asset", 2, 2, dropHash));
    REQUIRE_OK(media.put("image/jpeg", "another stale", 3, 3, moreHash));
    CHECK(media.count() == 3);

    std::size_t removed = 0;
    REQUIRE_OK(media.collectGarbage({keepHash}, removed));
    CHECK(removed == 2);
    CHECK(media.count() == 1);
    CHECK(media.contains(keepHash));
    CHECK_FALSE(media.contains(dropHash));
    CHECK_FALSE(media.contains(moreHash));

    // An empty live list removes everything.
    REQUIRE_OK(media.collectGarbage({}, removed));
    CHECK(removed == 1);
    CHECK(media.count() == 0);
}
