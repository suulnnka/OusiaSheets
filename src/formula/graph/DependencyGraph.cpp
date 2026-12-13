#include "formula/graph/DependencyGraph.h"

#include "core/model/Grid.h"
#include "formula/transpiler/FormulaCompiler.h"

#include <algorithm>

namespace ousia::formula {

namespace {

template <typename T>
void pushUnique(std::vector<T>& values, const T& value)
{
    if (std::find(values.begin(), values.end(), value) == values.end()) {
        values.push_back(value);
    }
}

} // namespace

core::ColumnKey queryTableNode(core::EntityId queryTableId)
{
    return core::ColumnKey{queryTableId, 0};
}

core::CellKey queryTableNodeKey(core::EntityId queryTableId)
{
    return core::CellKey{queryTableId, 0, 0};
}

bool isQueryTableNode(const core::ColumnKey& node)
{
    return node.colId == 0;
}

void DependencyGraph::clear()
{
    nodes_.clear();
    colRelDependents_.clear();
    absCellDependents_.clear();
    rangeSubscriptions_.clear();
    gridDependents_.clear();
    customFnDependents_.clear();
}

void DependencyGraph::addDependencies(const core::ColumnKey& key, Node& node)
{
    for (const auto& name : node.customFunctions) {
        pushUnique(customFnDependents_[name], key);
    }

    // A query table reading "every column" covers the whole grid.
    const auto wholeGrid = [](const RefSlot& ref) {
        return ref.kind == RefSlot::Kind::ColRange && ref.startColId == core::kInvalidId;
    };

    if (node.isQueryTable) {
        for (const GridColumnRef& source : node.sources) {
            pushUnique(gridDependents_[source.gridId], key);
            RefSlot ref;
            ref.kind = RefSlot::Kind::ColRange;
            ref.tableId = source.gridId;
            // Bands included: the header names the SQL columns, so editing a
            // header cell makes the query stale too.
            ref.includeBands = true;
            if (source.colId != core::kInvalidId) {
                ref.startColId = source.colId;
                ref.endColId = source.colId;
            }
            subscribe(source.gridId, RangeSubscription{key, ref});
        }
        return;
    }

    for (const RefSlot& ref : node.refs) {
        pushUnique(gridDependents_[ref.tableId], key);

        switch (ref.kind) {
        case RefSlot::Kind::ColRel: {
            // Which row a change reaches depends on the row it happens in:
            // decided in rowDependents().
            auto& subscribers = colRelDependents_[core::ColumnKey{ref.tableId, ref.colId}];
            if (std::find(subscribers.begin(), subscribers.end(), ColRelativeSub{key, ref.rowDelta}) == subscribers.end()) {
                subscribers.push_back(ColRelativeSub{key, ref.rowDelta});
            }
            continue;
        }
        case RefSlot::Kind::CellAbs:
            pushUnique(absCellDependents_[core::CellKey{ref.tableId, ref.rowId, ref.colId}], key);
            continue;
        case RefSlot::Kind::RangeAbs:
        case RefSlot::Kind::ColRange:
            break;
        }

        // A query table has no stored ids: its rows are its positions. An
        // area of it is followed like any other, the grid is just re-read.
        if (ref.tableId != core::kInvalidId && !wholeGrid(ref)) {
            if (const core::Grid* grid = locator_.gridById(ref.tableId); grid != nullptr && grid->isQueryTable()) {
                // The area changes whenever the query runs again.
                continue;
            }
        }
        subscribe(ref.tableId, RangeSubscription{key, ref});
    }
}

// A column subscribes to an area once per reference.
void DependencyGraph::subscribe(core::EntityId gridId, const RangeSubscription& subscription)
{
    auto& subscriptions = rangeSubscriptions_[gridId];
    const auto same = [&subscription](const RangeSubscription& existing) {
        return existing.consumerCol == subscription.consumerCol && existing.ref.kind == subscription.ref.kind
            && existing.ref.tableId == subscription.ref.tableId && existing.ref.startRowId == subscription.ref.startRowId
            && existing.ref.startColId == subscription.ref.startColId && existing.ref.endRowId == subscription.ref.endRowId
            && existing.ref.endColId == subscription.ref.endColId && existing.ref.includeBands == subscription.ref.includeBands;
    };
    if (std::find_if(subscriptions.begin(), subscriptions.end(), same) == subscriptions.end()) {
        subscriptions.push_back(subscription);
    }
}

void DependencyGraph::setFormula(const core::ColumnKey& column, const FormulaIr& ir)
{
    removeFormula(column);
    Node& node = nodes_[column];
    node.isQueryTable = false;
    node.refs = ir.refs;
    node.customFunctions = ir.customFunctions;
    addDependencies(column, node);
}

void DependencyGraph::forgetConsumer(const core::ColumnKey& consumer)
{
    const auto columnGone = [&consumer](const ColRelativeSub& sub) { return sub.consumerCol == consumer; };
    for (auto& [column, subs] : colRelDependents_) {
        std::erase_if(subs, columnGone);
    }
    const auto rangeGone = [&consumer](const RangeSubscription& sub) { return sub.consumerCol == consumer; };
    for (auto& [grid, subs] : rangeSubscriptions_) {
        std::erase_if(subs, rangeGone);
    }
    const auto drop = [&consumer](auto& index) {
        for (auto it = index.begin(); it != index.end();) {
            std::erase(it->second, consumer);
            it = it->second.empty() ? index.erase(it) : std::next(it);
        }
    };
    drop(absCellDependents_);
    drop(gridDependents_);
    drop(customFnDependents_);
    for (auto it = colRelDependents_.begin(); it != colRelDependents_.end();) {
        it = it->second.empty() ? colRelDependents_.erase(it) : std::next(it);
    }
    for (auto it = rangeSubscriptions_.begin(); it != rangeSubscriptions_.end();) {
        it = it->second.empty() ? rangeSubscriptions_.erase(it) : std::next(it);
    }
}

void DependencyGraph::removeFormula(const core::ColumnKey& column)
{
    if (nodes_.erase(column) == 0) {
        return;
    }
    forgetConsumer(column);
}

bool DependencyGraph::hasFormula(const core::ColumnKey& column) const
{
    const auto it = nodes_.find(column);
    return it != nodes_.end() && !it->second.isQueryTable;
}

const DependencyGraph::Node* DependencyGraph::node(const core::ColumnKey& column) const
{
    const auto it = nodes_.find(column);
    return it == nodes_.end() ? nullptr : &it->second;
}

void DependencyGraph::setQueryTable(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources)
{
    const core::ColumnKey key = queryTableNode(queryTableId);
    removeFormula(key);
    Node& node = nodes_[key];
    node.isQueryTable = true;
    node.sources = sources;
    addDependencies(key, node);
}

void DependencyGraph::removeQueryTable(core::EntityId queryTableId)
{
    removeFormula(queryTableNode(queryTableId));
}

void DependencyGraph::removeGrid(core::EntityId gridId)
{
    // Only the grid's own nodes go. The columns that read it stay, with a
    // reference nothing can resolve: they still have to be told about the
    // loss, and they keep watching in case the grid comes back.
    std::vector<core::ColumnKey> doomed;
    for (const auto& [key, node] : nodes_) {
        if (key.tableId == gridId) {
            doomed.push_back(key);
        }
    }
    for (const core::ColumnKey& key : doomed) {
        removeFormula(key);
    }
}

std::vector<core::ColumnKey> DependencyGraph::dependentsOfGrid(core::EntityId gridId) const
{
    const auto it = gridDependents_.find(gridId);
    return it == gridDependents_.end() ? std::vector<core::ColumnKey>{} : it->second;
}

std::vector<core::ColumnKey> DependencyGraph::dependentsOfCustomFunction(std::string_view name) const
{
    const auto it = customFnDependents_.find(std::string(name));
    return it == customFnDependents_.end() ? std::vector<core::ColumnKey>{} : it->second;
}

std::vector<core::ColumnKey> DependencyGraph::formulaColumns(core::EntityId tableId) const
{
    std::vector<core::ColumnKey> out;
    for (const auto& [key, node] : nodes_) {
        if (!node.isQueryTable && (tableId == core::kInvalidId || key.tableId == tableId)) {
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

std::vector<core::EntityId> DependencyGraph::queryTablesReading(core::EntityId gridId) const
{
    std::vector<core::EntityId> out;
    for (const auto& [key, node] : nodes_) {
        if (!node.isQueryTable) {
            continue;
        }
        for (const GridColumnRef& source : node.sources) {
            if (source.gridId == gridId) {
                out.push_back(key.tableId);
                break;
            }
        }
    }
    return out;
}

void DependencyGraph::rowDependents(const core::Grid& grid, int rowPos, int colPos, std::vector<core::CellKey>& out) const
{
    // Header and footer cells are never read through a relative reference.
    if (!grid.isBodyRow(rowPos) || colPos < 0 || colPos >= grid.colCount()) {
        return;
    }
    const auto it = colRelDependents_.find(core::ColumnKey{grid.id(), grid.colIdAt(colPos)});
    if (it == colRelDependents_.end()) {
        return;
    }
    // The subscriber of "B$1" at data row i reads data row i - 1: a change of
    // data row j reaches it at j + 1.
    const int index = rowPos - grid.firstBodyRow();
    for (const ColRelativeSub& sub : it->second) {
        const int target = index - sub.rowDelta;
        if (target < 0 || target >= grid.bodyRowCount()) {
            continue;
        }
        out.push_back(core::CellKey{grid.id(), grid.rowIdAt(grid.firstBodyRow() + target), sub.consumerCol.colId});
    }
}

void DependencyGraph::columnDependents(const core::Grid& grid, int rowPos, int colPos,
    std::vector<core::ColumnKey>& out) const
{
    if (rowPos >= 0 && rowPos < grid.rowCount() && colPos >= 0 && colPos < grid.colCount()) {
        if (const auto it = absCellDependents_.find(core::CellKey{grid.id(), grid.rowIdAt(rowPos), grid.colIdAt(colPos)});
            it != absCellDependents_.end()) {
            for (const core::ColumnKey& consumer : it->second) {
                pushUnique(out, consumer);
            }
        }
    }

    // A query table is a node of its own: every reader counts as its dependent.
    if (grid.isQueryTable()) {
        if (const auto it = gridDependents_.find(grid.id()); it != gridDependents_.end()) {
            for (const core::ColumnKey& consumer : it->second) {
                pushUnique(out, consumer);
            }
        }
        return;
    }

    const auto subscribers = rangeSubscriptions_.find(grid.id());
    if (subscribers == rangeSubscriptions_.end()) {
        return;
    }
    for (const RangeSubscription& subscription : subscribers->second) {
        const RefSlot& ref = subscription.ref;
        const bool wholeGrid = ref.kind == RefSlot::Kind::ColRange && ref.startColId == core::kInvalidId;
        const bool covered = wholeGrid || ([&] {
            const auto bounds = FormulaCompiler::resolveReference(grid, ref, grid.firstBodyRow());
            return bounds.has_value() && rowPos >= bounds->row1 && rowPos <= bounds->row2
                && colPos >= bounds->col1 && colPos <= bounds->col2;
        })();
        if (covered) {
            pushUnique(out, subscription.consumerCol);
        }
    }
}

} // namespace ousia::formula
