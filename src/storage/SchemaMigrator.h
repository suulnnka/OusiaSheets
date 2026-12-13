#pragma once

#include "core/model/Document.h"
#include "storage/SqliteConnection.h"

#include <string>
#include <vector>

namespace ousia::storage {

// Creates and upgrades the .ousia schema (doc 03 sections 4 and 7).
class SchemaMigrator {
public:
    // ASCII 'OSHT' (PRAGMA application_id).
    static constexpr int kApplicationId = 0x4F534854;
    static constexpr int kSchemaVersion = core::DocumentModel::kSchemaVersion;

    // Creates the complete schema of the current version, including the
    // v_cells_readable convenience view. The database must hold no tables.
    static core::Status initialize(SqliteConnection& db);

    // Inspects an opened database and brings it to the current schema:
    //  * empty file: initialised;
    //  * older schema: copied to "<path>.bak", then migrated inside one
    //    transaction (each step is a named migrate_vN_to_vN+1 function);
    //  * newer schema or a foreign application_id: refused, so that a
    //    document written by a newer build is never damaged;
    //  * current schema: no-op.
    // *log collects one line per action for the UI to show. *logPath* names
    // the document file; the backup is written next to it as "<logPath>.bak".
    // An existing backup is kept (never overwritten), so the pre-migration
    // state always survives a failed upgrade attempt.
    static core::Status prepare(SqliteConnection& db, const std::string& logPath, std::string* log = nullptr);

    // Test seam: identical to prepare(), but migrates to *targetVersion*
    // instead of kSchemaVersion so that multi-step chains can be exercised.
    static core::Status prepareTo(SqliteConnection& db, int targetVersion, const std::string& logPath,
        std::string* log = nullptr);

    static core::Status userVersion(const SqliteConnection& db, int& version);
    static core::Status applicationId(const SqliteConnection& db, int& applicationId);

    // One named migration step. Future schema versions only append entries;
    // prepare() chains the steps from the file's current version upwards.
    struct MigrationStep {
        int fromVersion;
        int toVersion;
        const char* name;
        core::Status (*apply)(SqliteConnection& db);
    };

    // The registry used by prepare(); contains the built-in steps unless
    // replaced through setMigrationSteps().
    static const std::vector<MigrationStep>& migrationSteps();
    // Test seam: replaces the registry for subsequent prepare() calls. Pass
    // an empty vector to restore the built-in steps.
    static void setMigrationSteps(std::vector<MigrationStep> steps);
};

} // namespace ousia::storage
