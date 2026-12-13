#include "formula/graph/DependencyGraph.h"

#include "core/model/Grid.h"
#include "formula/transpiler/FormulaCompiler.h"

#include <algorithm>
#include <tuple>

namespace ousia::formula {

namespace {

// Areas up to this many cells are tracked as exact point dependencies.
constexpr std::int64_t kPointLimit = 64;

template <typename T>
void eraseValue(std::vector<T>& values, const T& value)
{
    values.erase(std::remove(values.begin(), values.end(), value), values.end());
}

template <typename T>
void pushUnique(std::vector<T>& values, const T& value)
{
    if (std::find(values.begin(), values.end(), value) == values.end()) {
        values.push_back(value);
    }
}

} // namespace

core::CellKey queryTableNode(core::EntityId queryTableId)
{
    return core::CellKey{queryTableId, 0, 0};
}

bool isQueryTableNode(const core::CellKey& key)
{
    return key.rowId == 0 && key.colId == 0;
}

void DependencyGraph::clear()
{
    nodes_.clear();
    pointDependents_.clear();
    rangeDependents_.clear();
    gridDependents_.clear();
    customFunctionDependents_.clear();
}

void DependencyGraph::addDependencies(const core::CellKey& key, Node& node)
{
    for (const auto& name : node.customFunctions) {
        pushUnique(customFunctionDependents_[name], key);
    }
    for (const auto& ref : node.refs) {
        pushUnique(gridDependents_[ref.tableId], key);
        node.grids.push_back(ref.tableId);

        const core::Grid* grid = locator_.gridById(ref.tableId);
        if (grid == nullptr) {
            // The table is gone: nothing to watch until the reference is
            // repaired. The node stays so that it can still be found.
            continue;
        }

        if (ref.kind == RefSlot::Kind::Cell) {
            const core::CellKey target{ref.tableId, ref.startRowId, ref.startColId};
            pushUnique(pointDependents_[target], key);
            node.points.push_back(target);
            continue;
        }

        if (ref.kind == RefSlot::Kind::TitleCell || ref.kind == RefSlot::Kind::TitleRange) {
            // Which column carries the title is decided by the header cells,
            // so renaming a header must reach the formula as well.
            for (int r = 0; r < grid->headerRows(); ++r) {
                for (int c = 0; c < grid->colCount(); ++c) {
                    const core::CellKey title{ref.tableId, grid->rowIdAt(r), grid->colIdAt(c)};
                    pushUnique(pointDependents_[title], key);
                    node.points.push_back(title);
                }
            }
        }

        // A query table reading "every column" is always an area reference.
        const bool wholeGrid = ref.kind == RefSlot::Kind::ColRange && ref.startColId == core::kInvalidId;
        const auto bounds = wholeGrid ? std::nullopt : FormulaCompiler::resolveReference(*grid, ref, node.rowPos);
        if (bounds.has_value()) {
            const std::int64_t rows = bounds->row2 - bounds->row1 + 1;
            const std::int64_t cols = bounds->col2 - bounds->col1 + 1;
            if (rows > 0 && cols > 0 && rows * cols <= kPointLimit) {
                for (int r = bounds->row1; r <= bounds->row2; ++r) {
                    for (int c = bounds->col1; c <= bounds->col2; ++c) {
                        const core::CellKey target{ref.tableId, grid->rowIdAt(r), grid->colIdAt(c)};
                        pushUnique(pointDependents_[target], key);
                        node.points.push_back(target);
                    }
                }
                continue;
            }
        }
        // Large, still empty (growing) or unresolved areas stay dynamic.
        pushUnique(rangeDependents_[ref.tableId], key);
        node.areas.push_back(ref.tableId);
    }
}

void DependencyGraph::setFormula(const core::CellKey& cell, const FormulaIr& ir)
{
    removeFormula(cell);
    Node& node = nodes_[cell];
    node.isQueryTable = false;
    node.refs = ir.refs;
    node.customFunctions = ir.customFunctions;
    if (const core::Grid* grid = locator_.gridById(cell.tableId)) {
        node.rowPos = grid->rowPos(cell.rowId);
    }
    addDependencies(cell, node);
}

void DependencyGraph::removeFormula(const core::CellKey& cell)
{
    const auto it = nodes_.find(cell);
    if (it == nodes_.end()) {
        return;
    }
    // Every index entry this node owns is listed on the node, so removal
    // costs only its own dependencies.
    const Node node = std::move(it->second);
    nodes_.erase(it);
    const auto drop = [](auto& index, const auto& mapKey, const core::CellKey& consumer) {
        const auto found = index.find(mapKey);
        if (found == index.end()) {
            return;
        }
        eraseValue(found->second, consumer);
        if (found->second.empty()) {
            index.erase(found);
        }
    };
    for (const auto& target : node.points) {
        drop(pointDependents_, target, cell);
    }
    for (const auto& gridId : node.areas) {
        drop(rangeDependents_, gridId, cell);
    }
    for (const auto& gridId : node.grids) {
        drop(gridDependents_, gridId, cell);
    }
    for (const auto& name : node.customFunctions) {
        drop(customFunctionDependents_, name, cell);
    }
}

bool DependencyGraph::hasFormula(const core::CellKey& cell) const
{
    const auto it = nodes_.find(cell);
    return it != nodes_.end() && !it->second.isQueryTable;
}

bool DependencyGraph::isQueryTable(const core::CellKey& key) const
{
    const auto it = nodes_.find(key);
    return it != nodes_.end() && it->second.isQueryTable;
}

void DependencyGraph::setQueryTable(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources)
{
    removeFormula(queryTableNode(queryTableId));
    const core::CellKey key = queryTableNode(queryTableId);
    Node& node = nodes_[key];
    node.isQueryTable = true;
    for (const auto& source : sources) {
        RefSlot ref;
        ref.kind = RefSlot::Kind::ColRange;
        ref.includeBands = true;
        ref.tableId = source.gridId;
        ref.startColId = source.colId;
        ref.endColId = source.colId;
        node.refs.push_back(ref);
    }
    addDependencies(key, node);
}

void DependencyGraph::removeQueryTable(core::EntityId queryTableId)
{
    removeFormula(queryTableNode(queryTableId));
}

void DependencyGraph::refreshGrid(core::EntityId)
{
    // Small areas are tracked as exact points, so every node has to be
    // re-subscribed once rows or columns moved. The reverse indices are
    // keyed by consumer, which makes a full rebuild the simplest correct way.
    std::unordered_map<core::CellKey, Node, core::CellKey::Hash> nodes;
    nodes.swap(nodes_);
    pointDependents_.clear();
    rangeDependents_.clear();
    gridDependents_.clear();
    customFunctionDependents_.clear();
    for (auto& [key, node] : nodes) {
        Node fresh;
        fresh.isQueryTable = node.isQueryTable;
        fresh.refs = std::move(node.refs);
        fresh.customFunctions = std::move(node.customFunctions);
        if (!fresh.isQueryTable) {
            if (const core::Grid* grid = locator_.gridById(key.tableId)) {
                fresh.rowPos = grid->rowPos(key.rowId);
            }
        }
        addDependencies(key, fresh);
        nodes_.emplace(key, std::move(fresh));
    }
}

void DependencyGraph::removeGrid(core::EntityId gridId)
{
    // Only the grid's own nodes go. The cells that read it stay, with a
    // reference nothing can resolve: they still have to be told about the
    // loss, and they keep watching in case the reference is repaired.
    std::vector<core::CellKey> doomed;
    for (const auto& [key, node] : nodes_) {
        if (key.tableId == gridId) {
            doomed.push_back(key);
        }
    }
    for (const auto& key : doomed) {
        removeFormula(key);
    }
}

std::vector<core::CellKey> DependencyGraph::dependentsAtPosition(core::EntityId gridId, int rowPos, int colPos) const
{
    std::vector<core::CellKey> out;
    const core::Grid* grid = locator_.gridById(gridId);
    if (grid == nullptr) {
        return out;
    }
    if (const auto it = pointDependents_.find(core::CellKey{gridId, grid->rowIdAt(rowPos), grid->colIdAt(colPos)});
        it != pointDependents_.end()) {
        out = it->second;
    }
    const auto subscribers = rangeDependents_.find(gridId);
    if (subscribers != rangeDependents_.end()) {
        for (const auto& consumer : subscribers->second) {
            if (std::find(out.begin(), out.end(), consumer) != out.end()) {
                continue;
            }
            const auto it = nodes_.find(consumer);
            if (it == nodes_.end()) {
                continue;
            }
            for (const auto& ref : it->second.refs) {
                // A query table reading "every column" covers the whole grid.
                const bool wholeGrid = ref.kind == RefSlot::Kind::ColRange && ref.startColId == core::kInvalidId;
                const auto bounds = wholeGrid ? std::nullopt : FormulaCompiler::resolveReference(*grid, ref, it->second.rowPos);
                const bool covered = wholeGrid
                    || (bounds.has_value() && !bounds->isEmpty() && rowPos >= bounds->row1 && rowPos <= bounds->row2
                        && colPos >= bounds->col1 && colPos <= bounds->col2);
                if (covered) {
                    out.push_back(consumer);
                    break;
                }
            }
        }
    }
    return out;
}

std::vector<core::CellKey> DependencyGraph::dependentsOf(const core::CellKey& cell) const
{
    const core::Grid* grid = locator_.gridById(cell.tableId);
    if (grid == nullptr) {
        return {};
    }
    const int rowPos = grid->rowPos(cell.rowId);
    const int colPos = grid->colPos(cell.colId);
    return rowPos >= 0 && colPos >= 0 ? dependentsAtPosition(cell.tableId, rowPos, colPos) : std::vector<core::CellKey>{};
}

std::vector<core::CellKey> DependencyGraph::dependentsOfGrid(core::EntityId gridId) const
{
    const auto it = gridDependents_.find(gridId);
    return it == gridDependents_.end() ? std::vector<core::CellKey>{} : it->second;
}

std::vector<core::CellKey> DependencyGraph::dependentsOfCustomFunction(std::string_view name) const
{
    const auto it = customFunctionDependents_.find(std::string(name));
    return it == customFunctionDependents_.end() ? std::vector<core::CellKey>{} : it->second;
}

std::vector<core::CellKey> DependencyGraph::formulaCells(core::EntityId gridId) const
{
    std::vector<core::CellKey> out;
    for (const auto& [key, node] : nodes_) {
        if (!node.isQueryTable && (gridId == core::kInvalidId || key.tableId == gridId)) {
            out.push_back(key);
        }
    }
    return out;
}

std::vector<core::EntityId> DependencyGraph::queryTables() const
{
    std::vector<core::EntityId> out;
    for (const auto& [key, node] : nodes_) {
        if (node.isQueryTable) {
            out.push_back(key.tableId);
        }
    }
    return out;
}

} // namespace ousia::formula
