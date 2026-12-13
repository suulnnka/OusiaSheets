#pragma once

#include "core/model/Document.h"
#include "core/model/Grid.h"
#include "core/types/EntityId.h"

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct sqlite3;

namespace ousia::sql {

// Quotes *name* as a double-quoted SQL identifier (internal quotes doubled),
// used for document-derived table and column names in internal statements.
std::string quoteSqlIdentifier(std::string_view name);

// One SQL-visible data column of a virtual table projection (doc 06 section
// 3.1): the deduplicated SQL name plus the grid column position it reads.
struct OusiaVTabColumn {
    std::string name; // "金额", "金额_2", "C", ...
    int colPos = 0;   // grid column position backing the column
};

// Per-statement state shared by the virtual table cursors with the engine:
// where warnings go, which document supplies qualified names for them and
// which error cells were already reported (one warning per cell, not per
// scan).
struct OusiaVTabRunState {
    const core::DocumentModel* document = nullptr;
    std::vector<std::string> warnings;
    std::set<std::pair<std::uint64_t, std::uint64_t>> reportedErrorCells;
};

// Records the "formula result is an error, mapped to NULL" warning for one
// cell of *grid* (used by xColumn when it meets an error value).
void noteCellError(OusiaVTabRunState& state, const core::Grid* grid, int rowPos, int colPos);

// The sqlite3 virtual table module ("ousia_grid") that projects a document
// grid as a read-only SQL table (doc 06 section 3). One module registration
// per connection; one virtual table instance per registered grid name
// (qualified, short and their $visible variants).
//
// The module args of the CREATE VIRTUAL TABLE statement carry the full
// projection state (grid pointer, visibility flag, warning sink, columns), so
// an instance never has to reach back into the engine to (re)connect.
class OusiaVTabModule {
public:
    // Immutable description of one virtual table instance. *grid must stay
    // alive (structure unchanged) until the table is dropped again.
    struct Descriptor {
        const core::Grid* grid = nullptr;
        bool visibleOnly = false;              // "$visible": skip hidden and filtered-out rows
        OusiaVTabRunState* runState = nullptr; // non-owning warning sink
        std::vector<OusiaVTabColumn> columns;  // data columns in order
    };

    // Registers the module on *db*; call once per connection. False when
    // sqlite3_create_module failed (message goes to sqlite3_errmsg).
    static bool registerModule(sqlite3* db);

    // Internal CREATE VIRTUAL TABLE statement instantiating *descriptor* under
    // *tableName* (a raw name; the statement quotes it). Must run while the
    // read-only authorizer is uninstalled.
    static std::string createSql(std::string_view tableName, const Descriptor& descriptor);
};

} // namespace ousia::sql
