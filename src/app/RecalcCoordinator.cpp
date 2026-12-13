#include "app/RecalcCoordinator.h"

#include "core/model/Document.h"
#include "core/model/Grid.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "formula/graph/DependencyGraph.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace ousia::app {

namespace {

using Clock = std::chrono::steady_clock;

using EventKind = core::DocumentChangeEvent::Kind;

// Sums the reports of the several runs one unit of work may need.
void addReport(formula::RecalcReport& total, formula::RecalcReport part)
{
    total.changedCells.insert(total.changedCells.end(), part.changedCells.begin(), part.changedCells.end());
    total.changedQueryTables.insert(
        total.changedQueryTables.end(), part.changedQueryTables.begin(), part.changedQueryTables.end());
    total.cycles.insert(total.cycles.end(), part.cycles.begin(), part.cycles.end());
    total.pending.insert(total.pending.end(), part.pending.begin(), part.pending.end());
    total.evaluated += part.evaluated;
    total.skipped += part.skipped;
    total.refreshed += part.refreshed;
    total.elapsedMs += part.elapsedMs;
    total.cancelled = total.cancelled || part.cancelled;
}

template <typename T>
void pushUnique(std::vector<T>& values, const T& value)
{
    if (std::find(values.begin(), values.end(), value) == values.end()) {
        values.push_back(value);
    }
}

} // namespace

RecalcCoordinator::RecalcCoordinator(core::DocumentModel& model, formula::FormulaEngine& formulas, Listener& listener)
    : model_(model)
    , formulas_(formulas)
    , listener_(listener)
{
    documentReplaced();
}

void RecalcCoordinator::documentReplaced()
{
    if (!pending_.empty()) {
        pending_.clear();
        listener_.recalculationDeferred(false);
    }
    grids_.clear();
    for (const core::Grid* grid : model_.grids()) {
        grids_.insert(grid->id());
    }
    scriptNames_ = formulas_.customFunctionNames();
    schemaDirty_ = true;
}

formula::RecalcReport RecalcCoordinator::process(const std::vector<core::DocumentChangeEvent>& events)
{
    // Only the events present on entry are inputs; the recalculation below
    // appends its own result events to the same vector.
    const std::size_t inputCount = events.size();
    formula::RecalcReport report;
    const bool hadPending = !pending_.empty();
    const std::unordered_set<core::EntityId> before = grids_;

    // 1. The grids that appeared or disappeared, whatever the events say.
    const std::vector<core::Grid*> current = model_.grids();
    std::unordered_set<core::EntityId> nowIds;
    nowIds.reserve(current.size());
    for (const core::Grid* grid : current) {
        nowIds.insert(grid->id());
    }
    for (const core::EntityId id : before) {
        if (nowIds.count(id) == 0) {
            formulas_.afterGridRemoved(id);
            schemaDirty_ = true;
        }
    }
    std::vector<core::CellKey> seeds;
    std::vector<core::CellKey> querySeeds;
    bool arrivedWithFormulas = false; // its formulas' text names what it came with
    for (const core::Grid* grid : current) {
        if (before.count(grid->id()) != 0) {
            continue;
        }
        schemaDirty_ = true;
        if (const auto* table = dynamic_cast<const core::Table*>(grid)) {
            // A table new to the engine brings its column formulas along;
            // what reads it is stale, since references to it resolve now.
            formulas_.syncTable(*table);
            formulas_.afterGridAdded(table->id());
            for (const core::Table::Column& column : table->cols) {
                arrivedWithFormulas = arrivedWithFormulas || column.isFormula();
            }
        } else if (dynamic_cast<const core::QueryTable*>(grid) != nullptr) {
            formulas_.setQueryTable(grid->id(), {});
            querySeeds.push_back(formula::queryTableNodeKey(grid->id()));
        }
    }
    grids_ = std::move(nowIds);

    // 2. Structural changes tell the formula engine what it must compute
    //    again; row and column changes also invalidate the SQL schema. An
    //    object replaced in place (removed and added again with the same id
    //    inside one unit) is a schema change too and gives its query another
    //    run.
    // What the structure events mean for the formulas, per table.
    std::unordered_map<core::EntityId, formula::StructureChange> changes;
    // A formula's text shows other rows, columns and names. A copied table
    // reads the copies of what it read: its text is written again for them.
    bool titlesMoved = arrivedWithFormulas;
    const auto changeOf = [this, &changes](core::EntityId tableId) -> formula::StructureChange& {
        return changes[tableId];
    };
    for (std::size_t i = 0; i < inputCount; ++i) {
        const core::DocumentChangeEvent& event = events[i];
        // The name of a sheet qualifies its tables in SQL statements.
        if (event.kind == EventKind::SheetChanged) {
            schemaDirty_ = true;
            titlesMoved = true;
        }
        const bool gridExists = model_.gridById(event.objectId) != nullptr;
        if (!gridExists) {
            continue;
        }
        switch (event.kind) {
        case EventKind::RowsChanged:
            // A resized or restyled row is current as it is; rows that are
            // new or moved change what the formulas read.
            titlesMoved = true;
            schemaDirty_ = true;
            if (event.rowChange == core::DocumentChangeEvent::RowChange::Inserted) {
                formula::StructureChange& change = changeOf(event.objectId);
                change.insertedRows.insert(change.insertedRows.end(), event.rowIds.begin(), event.rowIds.end());
            } else if (event.rowChange == core::DocumentChangeEvent::RowChange::Reordered) {
                changeOf(event.objectId).rowsReordered = true;
            }
            break;
        case EventKind::RowsRemoved:
            changeOf(event.objectId).rowsRemoved = true;
            titlesMoved = true;
            schemaDirty_ = true;
            break;
        case EventKind::ColsChanged:
            // A column may carry a formula now, or have lost it.
            formulas_.syncTableById(event.objectId);
            titlesMoved = true;
            schemaDirty_ = true;
            if (event.colChange == core::DocumentChangeEvent::ColumnChange::Inserted) {
                changeOf(event.objectId).columnsChanged = true;
            }
            break;
        case EventKind::ColsRemoved:
            formulas_.syncTableById(event.objectId);
            changeOf(event.objectId).columnsChanged = true;
            titlesMoved = true;
            schemaDirty_ = true;
            break;
        case EventKind::TableOptionsChanged:
            // The header band decides which cells name the SQL columns; the
            // engine finds out whether it moved, which rows a formula computes.
            changeOf(event.objectId).optionsChanged = true;
            titlesMoved = true;
            schemaDirty_ = true;
            break;
        case EventKind::ObjectChanged:
            schemaDirty_ = true; // a grid's name is part of the schema
            titlesMoved = true;
            break;
        case EventKind::ObjectRemoved:
        case EventKind::ObjectAdded:
            if (before.count(event.objectId) != 0) {
                schemaDirty_ = true;
                if (model_.queryTableById(event.objectId) != nullptr) {
                    pushUnique(querySeeds, formula::queryTableNodeKey(event.objectId));
                }
            }
            break;
        default:
            break;
        }
    }
    for (const auto& [tableId, change] : changes) {
        formulas_.afterStructureChanged(tableId, change);
    }

    // 3. The script library was replaced: reload it and recompute every
    //    formula column that calls a function of the old or the new name set.
    bool scriptsChanged = false;
    for (std::size_t i = 0; i < inputCount && !scriptsChanged; ++i) {
        scriptsChanged = events[i].kind == EventKind::CustomFunctionsChanged;
    }
    if (scriptsChanged) {
        const std::vector<std::string> errors = formulas_.loadCustomFunctions();
        if (!errors.empty()) {
            listener_.scriptErrors(errors);
        }
        std::vector<std::string> names = scriptNames_;
        for (const std::string& name : formulas_.customFunctionNames()) {
            pushUnique(names, name);
        }
        for (const std::string& name : names) {
            formulas_.afterCustomFunctionChanged(name);
        }
        scriptNames_ = formulas_.customFunctionNames();
    }

    // 4. A query table whose record changed (statement, result, error) runs again.
    for (std::size_t i = 0; i < inputCount; ++i) {
        const core::DocumentChangeEvent& event = events[i];
        if (event.kind == EventKind::ObjectChanged && model_.queryTableById(event.objectId) != nullptr) {
            pushUnique(querySeeds, formula::queryTableNodeKey(event.objectId));
        }
    }

    // 5. Edited cells; a header cell names an SQL column and may name a
    //    column in a formula, so the schema and the formulas' text follow it.
    for (std::size_t i = 0; i < inputCount; ++i) {
        const core::DocumentChangeEvent& event = events[i];
        if (event.kind != EventKind::CellsChanged) {
            continue;
        }
        for (const core::CellKey& key : event.cells) {
            if (const core::Table* table = model_.tableById(key.tableId); table != nullptr) {
                pushUnique(seeds, key);
                if (table->rowPos(key.rowId) >= 0 && table->rowPos(key.rowId) < table->headerRows()) {
                    schemaDirty_ = true;
                    titlesMoved = true;
                }
            } else if (model_.gridById(key.tableId) != nullptr) {
                pushUnique(seeds, key);
            }
        }
    }

    // The text of a column formula names rows, columns and tables by their
    // current place and name: what moved or was renamed is written again.
    if (titlesMoved) {
        formulas_.refreshSources();
    }

    // Deferred work is never lost: it joins the seeds of this run.
    for (const core::CellKey& key : pending_) {
        pushUnique(seeds, key);
    }
    pending_.clear();
    for (const core::CellKey& key : querySeeds) {
        pushUnique(seeds, key);
    }

    // With no edited cell there may still be a column that a new formula, a
    // structural change or an arrived table made stale.
    if (autoRecalc_ && (!seeds.empty() || formulas_.hasStaleWork())) {
        addReport(report, run(seeds));
    }
    pending_ = report.pending;
    const bool nowPending = !pending_.empty();
    if (nowPending != hadPending) {
        listener_.recalculationDeferred(nowPending);
    }
    return report;
}

formula::RecalcReport RecalcCoordinator::recalculateAll()
{
    const bool hadPending = !pending_.empty();
    pending_.clear(); // recalcAll() subsumes whatever was waiting
    const auto deadline = Clock::now() + budget_;
    const auto checker = [deadline] { return Clock::now() >= deadline; };
    formula::RecalcReport report = formulas_.recalcAll(checker);
    pending_ = report.pending;
    const bool nowPending = !pending_.empty();
    if (nowPending != hadPending) {
        listener_.recalculationDeferred(nowPending);
    }
    return report;
}

std::optional<formula::RecalcReport> RecalcCoordinator::continueSlice()
{
    if (pending_.empty()) {
        return std::nullopt;
    }
    std::vector<core::CellKey> seeds = std::move(pending_);
    pending_.clear();
    // A slice must make progress even with a budget of zero: the checker
    // lets the first node through and only then watches the deadline.
    const auto deadline = Clock::now() + budget_;
    bool firstNode = true;
    const auto checker = [deadline, &firstNode] {
        if (firstNode) {
            firstNode = false;
            return false;
        }
        return Clock::now() >= deadline;
    };
    formula::RecalcReport report = formulas_.recalc(seeds, checker);
    pending_ = report.pending;
    if (pending_.empty()) {
        listener_.recalculationDeferred(false);
    }
    listener_.sliceFinished(report);
    return report;
}

void RecalcCoordinator::cancel()
{
    if (pending_.empty()) {
        return;
    }
    pending_.clear();
    listener_.recalculationDeferred(false);
}

formula::RecalcReport RecalcCoordinator::run(const std::vector<core::CellKey>& seeds)
{
    const auto deadline = Clock::now() + budget_;
    const auto checker = [deadline] { return Clock::now() >= deadline; };
    return formulas_.recalc(seeds, checker);
}

} // namespace ousia::app
