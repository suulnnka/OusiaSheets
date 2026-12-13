#pragma once

#include "formula/transpiler/FormulaIr.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ousia::core {
class Grid;
}

namespace ousia::formula {

// Resolves grids for the graph while it matches range subscriptions.
class GridLocator {
public:
    virtual ~GridLocator() = default;
    virtual const core::Grid* gridById(core::EntityId id) const = 0;
};

// Query tables take part in the graph as pseudo cells with rowId == colId == 0.
core::CellKey queryTableNode(core::EntityId queryTableId);
bool isQueryTableNode(const core::CellKey& key);

// A column a query table reads; colId == kInvalidId means every column.
struct GridColumnRef {
    core::EntityId gridId = core::kInvalidId;
    core::EntityId colId = core::kInvalidId;
};

// Hybrid dependency index (doc 04 section 5.1): exact point dependents for
// single-cell references and small areas, per-table range subscriptions for
// large or growing areas, and a separate index for user-defined functions.
//
// Edges are stored with stable ids. Whether a subscription covers a changed
// cell is decided when asked, so inserting a row inside a referenced area
// needs no bookkeeping here.
class DependencyGraph {
public:
    explicit DependencyGraph(const GridLocator& locator) : locator_(locator) {}

    void clear();

    // Registers a formula cell, replacing its previous dependencies.
    void setFormula(const core::CellKey& cell, const FormulaIr& ir);
    void removeFormula(const core::CellKey& cell);
    bool hasFormula(const core::CellKey& cell) const;

    // A query table depends on every cell of the listed grid columns.
    void setQueryTable(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources);
    void removeQueryTable(core::EntityId queryTableId);

    // Forgets the grid's own nodes and everything that reads it.
    void removeGrid(core::EntityId gridId);

    // Re-evaluates the subscriptions of every node reading *gridId*. Needed
    // after a structural change (rows or columns inserted, removed, moved),
    // because small areas are tracked as exact points.
    void refreshGrid(core::EntityId gridId);

    // --- queries ------------------------------------------------------------------------
    // Formula cells that directly depend on the cell.
    std::vector<core::CellKey> dependentsOf(const core::CellKey& cell) const;
    // Formula cells that directly depend on the cell at a visual position.
    std::vector<core::CellKey> dependentsAtPosition(core::EntityId gridId, int rowPos, int colPos) const;
    // Formula cells that directly depend on any cell of the grid.
    std::vector<core::CellKey> dependentsOfGrid(core::EntityId gridId) const;
    std::vector<core::CellKey> dependentsOfCustomFunction(std::string_view name) const;

    // Formula cells of one grid.
    std::vector<core::CellKey> formulaCells(core::EntityId gridId) const;
    std::vector<core::EntityId> queryTables() const;
    bool contains(const core::CellKey& key) const { return nodes_.count(key) != 0; }
    bool isQueryTable(const core::CellKey& key) const;
    std::size_t nodeCount() const { return nodes_.size(); }

private:
    struct Node {
        bool isQueryTable = false;
        int rowPos = -1; // row of the formula, for "@[title]" references
        std::vector<RefSlot> refs;
        std::vector<std::string> customFunctions;
        // Index entries this node owns, so that removing it costs only its
        // own dependencies.
        std::vector<core::CellKey> points;
        std::vector<core::EntityId> areas;
        std::vector<core::EntityId> grids;
    };

    void addDependencies(const core::CellKey& key, Node& node);

    const GridLocator& locator_;
    std::unordered_map<core::CellKey, Node, core::CellKey::Hash> nodes_;
    std::unordered_map<core::CellKey, std::vector<core::CellKey>, core::CellKey::Hash> pointDependents_;
    std::unordered_map<core::EntityId, std::vector<core::CellKey>> rangeDependents_;   // grid -> consumers with area references
    std::unordered_map<core::EntityId, std::vector<core::CellKey>> gridDependents_;    // grid -> every consumer reading it
    std::unordered_map<std::string, std::vector<core::CellKey>> customFunctionDependents_;
};

} // namespace ousia::formula
