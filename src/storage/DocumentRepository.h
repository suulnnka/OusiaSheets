#pragma once

#include "core/model/Document.h"
#include "storage/MediaStore.h"
#include "storage/SchemaMigrator.h"
#include "storage/SqliteConnection.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace ousia::storage {

// Reads and writes .ousia documents (doc 03).
//
// The in-memory core::DocumentModel is the single source of truth. Every
// user change is reported as core::DocumentChangeEvent objects and persist()
// turns them into one incremental SQLite transaction. The repository keeps no
// state of its own besides the connection, so memory and disk cannot diverge
// after a successful persist().
//
// Conditional highlighting rules are stored row by row in conditional_rules.
// Table::conditionalRulesJson is an array of objects:
//   { "id": 12, "scope": { "rows": [rowId, ...], "cols": [colId, ...] },
//     "priority": 0, "kind": "gt", "expr": "100", "styleId": 3, "enabled": true }
// "id" is a document id allocated by the caller, an empty scope covers the
// whole table, "kind" is one of gt | lt | eq | ne | between | contains |
// js_expr. The scope is stored verbatim as scope_json.
class SqliteDocumentRepository {
public:
    SqliteDocumentRepository() = default;
    ~SqliteDocumentRepository();

    SqliteDocumentRepository(const SqliteDocumentRepository&) = delete;
    SqliteDocumentRepository& operator=(const SqliteDocumentRepository&) = delete;

    // ---- lifecycle ------------------------------------------------------------------
    // Creates a new file and writes the whole model. An existing file and its
    // -wal / -shm companions are replaced.
    core::Status create(const std::filesystem::path& path, const core::DocumentModel& model);
    // Opens an existing file, migrates it when needed and loads it into
    // *model* (cleared first). Emits one DocumentReloaded event.
    core::Status open(const std::filesystem::path& path, core::DocumentModel& model, std::string* log = nullptr);
    // Rewrites the complete document in one transaction.
    core::Status saveAll(const core::DocumentModel& model);
    // Applies the changes in one BEGIN IMMEDIATE transaction. On failure the
    // transaction is rolled back and the message explains why.
    core::Status persist(const core::DocumentModel& model, const std::vector<core::DocumentChangeEvent>& events);
    // WAL checkpoint(TRUNCATE) and close, leaving a single tidy file.
    core::Status close();

    bool isOpen() const { return db_.isOpen(); }
    const std::filesystem::path& path() const { return path_; }

    // ---- maintenance ----------------------------------------------------------------
    // PRAGMA wal_checkpoint(PASSIVE); safe to call periodically.
    core::Status checkpointPassive();
    // "Save as" / clean copy: VACUUM INTO a new file. The target must not exist.
    core::Status vacuumInto(const std::filesystem::path& target) const;
    // Deletes style and format rows that nothing references; returns the counts.
    core::Status collectPoolGarbage(const core::DocumentModel& model, std::size_t& removedStyles,
        std::size_t& removedFormats);

    MediaStore& media() { return media_; }
    SqliteConnection& connection() { return db_; }
    const SqliteConnection& connection() const { return db_; }

private:
    SqliteConnection db_;
    MediaStore media_{db_};
    std::filesystem::path path_;
};

} // namespace ousia::storage
