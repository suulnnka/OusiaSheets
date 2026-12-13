#pragma once

#include "formula/transpiler/FormulaIr.h"

#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ousia::core {
class Grid;
struct CellKey;
}

namespace ousia::formula {

// Resolves grids for the graph while it matches subscriptions.
class GridLocator {
public:
    virtual ~GridLocator() = default;
    virtual const core::Grid* gridById(core::EntityId id) const = 0;
};

// Query tables take part in the graph as a node of their own: a column key
// with no column, which is also how recalculation names it.
core::ColumnKey queryTableNode(core::EntityId queryTableId);
core::CellKey queryTableNodeKey(core::EntityId queryTableId);
bool isQueryTableNode(const core::ColumnKey& node);

// A column a query table reads; colId == kInvalidId means every column.
struct GridColumnRef {
    core::EntityId gridId = core::kInvalidId;
    core::EntityId colId = core::kInvalidId;
};

// One formula column that reads a column of its own table so many data rows
// up or down: the column `余额$1` of "余额" has rowDelta -1 (doc 04 section 5.1).
struct ColRelativeSub {
    core::ColumnKey consumerCol;
    std::int32_t rowDelta = 0; // 0 = this row, -N = N rows up ($N), +N = N rows down ($-N)

    friend bool operator==(const ColRelativeSub&, const ColRelativeSub&) = default;
};

// A formula column (or a query table) that reads an area of a table: a
// rectangle by its corner names, or whole columns.
struct RangeSubscription {
    core::ColumnKey consumerCol;
    RefSlot ref; // RangeAbs, or ColRange with the columns it spans
};

// Two-layer dependency index (doc 04 section 5.1): the formula of a column is
// subscribed once — by the columns it reads row by row, by the cells it reads
// by name and by the areas it reads — and which row instances a change
// reaches is worked out when asked. 50,000 rows reading "B:B" make one
// subscription, not 50,000.
//
// Edges are stored with stable ids. Whether a subscription covers a changed
// cell is decided when asked, so inserting a row inside a referenced area
// needs no bookkeeping here.
class DependencyGraph {
public:
    explicit DependencyGraph(const GridLocator& locator) : locator_(locator) {}

    // What a registered node reads.
    struct Node {
        bool isQueryTable = false;
        // The references of a formula column's formula.
        std::vector<RefSlot> refs;
        // The columns a query table reads.
        std::vector<GridColumnRef> sources;
        std::vector<std::string> customFunctions;
    };

    void clear();

    // Registers the formula of a column, replacing its previous dependencies.
    // An empty IR stands for a source that does not compile.
    void setFormula(const core::ColumnKey& column, const FormulaIr& ir);
    void removeFormula(const core::ColumnKey& column);
    bool hasFormula(const core::ColumnKey& column) const;
    // Null for nodes that are not registered.
    const Node* node(const core::ColumnKey& column) const;

    // A query table depends on the cells of the listed grid columns.
    void setQueryTable(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources);
    void removeQueryTable(core::EntityId queryTableId);

    // Forgets the grid's own nodes and everything that reads it.
    void removeGrid(core::EntityId gridId);

    // --- queries ------------------------------------------------------------------------
    // Formula columns and query tables that read anything of the grid.
    std::vector<core::ColumnKey> dependentsOfGrid(core::EntityId gridId) const;
    std::vector<core::ColumnKey> dependentsOfCustomFunction(std::string_view name) const;

    // Formula columns; with *tableId*, those of that table only.
    std::vector<core::ColumnKey> formulaColumns(core::EntityId tableId = core::kInvalidId) const;
    std::vector<core::EntityId> queryTables() const;
    // Query tables that read *gridId*.
    std::vector<core::EntityId> queryTablesReading(core::EntityId gridId) const;

    // --- consumers of a changed value -----------------------------------------------------
    // The formula instances that read the cell at (rowPos, colPos) of *grid*
    // through a relative reference: the row so many rows up or down of each
    // subscriber of the column.
    void rowDependents(const core::Grid& grid, int rowPos, int colPos, std::vector<core::CellKey>& out) const;
    // The nodes that read the cell at (rowPos, colPos) of *grid* as a whole:
    // by its name, through an area, or — *grid* being a query table — by
    // querying it. All of a formula column's rows are meant.
    void columnDependents(const core::Grid& grid, int rowPos, int colPos, std::vector<core::ColumnKey>& out) const;

private:
    void addDependencies(const core::ColumnKey& key, Node& node);
    void subscribe(core::EntityId gridId, const RangeSubscription& subscription);
    // Drops every index entry that names *consumer*.
    void forgetConsumer(const core::ColumnKey& consumer);

    const GridLocator& locator_;
    std::unordered_map<core::ColumnKey, Node, core::ColumnKey::Hash> nodes_;
    // Column -> the formula columns reading its data rows row by row.
    std::unordered_map<core::ColumnKey, std::vector<ColRelativeSub>, core::ColumnKey::Hash> colRelDependents_;
    // Cell named by its name -> the formula columns reading it.
    std::unordered_map<core::CellKey, std::vector<core::ColumnKey>, core::CellKey::Hash> absCellDependents_;
    // Grid -> the nodes reading an area of it.
    std::unordered_map<core::EntityId, std::vector<RangeSubscription>> rangeSubscriptions_;
    // Grid -> every node reading it.
    std::unordered_map<core::EntityId, std::vector<core::ColumnKey>> gridDependents_;
    std::unordered_map<std::string, std::vector<core::ColumnKey>> customFnDependents_;
};

} // namespace ousia::formula
