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

// Rows/columns were inserted, removed, moved or the bands changed: the
// dependents must be re-subscribed and their displayed source rewritten.
bool isStructureKind(EventKind kind)
{
    switch (kind) {
    case EventKind::RowsChanged:
    case EventKind::RowsRemoved:
    case EventKind::ColsChanged:
    case EventKind::ColsRemoved:
    case EventKind::TableOptionsChanged:
        return true;
    default:
        return false;
    }
}

// The row count and the header titles define the SQL schema.
bool isRowColKind(EventKind kind)
{
    switch (kind) {
    case EventKind::RowsChanged:
    case EventKind::RowsRemoved:
    case EventKind::ColsChanged:
    case EventKind::ColsRemoved:
        return true;
    default:
        return false;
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
            addReport(report, formulas_.afterGridRemoved(id));
            schemaDirty_ = true;
        }
    }
    std::vector<core::CellKey> seeds;
    std::vector<core::CellKey> querySeeds;
    for (const core::Grid* grid : current) {
        if (before.count(grid->id()) != 0) {
            continue;
        }
        schemaDirty_ = true;
        if (const auto* table = dynamic_cast<const core::Table*>(grid)) {
            for (const auto& row : table->rows) {
                for (const auto& [colId, cell] : row.cells) {
                    if (cell.isFormula()) {
                        formulas_.registerCell(core::CellKey{table->id(), row.id, colId});
                    }
                }
            }
        } else if (const auto* queryTable = dynamic_cast<const core::QueryTable*>(grid)) {
            formulas_.setQueryTable(queryTable->id(), {});
            querySeeds.push_back(formula::queryTableNode(queryTable->id()));
        }
    }
    grids_ = std::move(nowIds);

    // 2. Structural changes re-subscribe the dependents; row/column changes
    //    also invalidate the SQL schema. An object replaced in place (removed
    //    and added again with the same id inside one unit) is a schema change
    //    too and gives its query another run.
    std::unordered_set<core::EntityId> structured;
    for (std::size_t i = 0; i < inputCount; ++i) {
        const core::DocumentChangeEvent& event = events[i];
        // The name of a sheet qualifies its tables in SQL statements.
        if (event.kind == EventKind::SheetChanged) {
            schemaDirty_ = true;
        }
        const bool gridExists = model_.gridById(event.objectId) != nullptr;
        if (!gridExists) {
            continue;
        }
        if (isStructureKind(event.kind)) {
            if (structured.insert(event.objectId).second) {
                addReport(report, formulas_.afterStructureChanged(event.objectId));
            }
            // The header band decides which cells name the SQL columns.
            if (isRowColKind(event.kind) || event.kind == EventKind::TableOptionsChanged) {
                schemaDirty_ = true;
            }
        } else if (event.kind == EventKind::ObjectChanged) {
            schemaDirty_ = true; // a grid's name is part of the schema
        } else if ((event.kind == EventKind::ObjectRemoved || event.kind == EventKind::ObjectAdded)
            && before.count(event.objectId) != 0) {
            schemaDirty_ = true;
            if (model_.queryTableById(event.objectId) != nullptr) {
                pushUnique(querySeeds, formula::queryTableNode(event.objectId));
            }
        }
    }

    // 3. The script library was replaced: reload it and recompute every
    //    formula that calls a function of the old or the new name set.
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
            for (const core::CellKey& caller : formulas_.dependentsOfCustomFunction(name)) {
                pushUnique(seeds, caller);
            }
        }
        scriptNames_ = formulas_.customFunctionNames();
    }

    // 4. A query table whose record changed (statement, result, error) runs again.
    for (std::size_t i = 0; i < inputCount; ++i) {
        const core::DocumentChangeEvent& event = events[i];
        if (event.kind == EventKind::ObjectChanged && model_.queryTableById(event.objectId) != nullptr) {
            pushUnique(querySeeds, formula::queryTableNode(event.objectId));
        }
    }

    // 5. Edited cells; a formula installed in this unit is registered but not
    //    yet computed, so its key seeds the run as well.
    for (std::size_t i = 0; i < inputCount; ++i) {
        const core::DocumentChangeEvent& event = events[i];
        if (event.kind != EventKind::CellsChanged) {
            continue;
        }
        for (const core::CellKey& key : event.cells) {
            if (const core::Table* table = model_.tableById(key.tableId); table != nullptr) {
                pushUnique(seeds, key);
                // A header cell names an SQL column: the schema is stale.
                if (table->rowPos(key.rowId) < table->headerRows()) {
                    schemaDirty_ = true;
                }
            } else if (model_.gridById(key.tableId) != nullptr) {
                pushUnique(seeds, key);
            }
        }
    }

    // Deferred work is never lost: it joins the seeds of this run.
    for (const core::CellKey& key : pending_) {
        pushUnique(seeds, key);
    }
    pending_.clear();
    for (const core::CellKey& key : querySeeds) {
        pushUnique(seeds, key);
    }

    if (autoRecalc_ && !seeds.empty()) {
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
