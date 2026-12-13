#pragma once

#include "core/model/Document.h"
#include "formula/FormulaEngine.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace ousia::app {

// Keeps the formula graph and the SQL schema in step with the document and
// recomputes what went stale, in slices of a time budget (doc 02 section 5.1):
// an edit usually settles within the budget and the screen shows the final
// result at once; what is left continues in later slices while the affected
// cells keep their previous value.
//
// The coordinator belongs to the thread that owns the document. Changes it
// makes (cached results, rewritten formula text, query results) are reported
// through the model's event sink like any other change.
class RecalcCoordinator {
public:
    class Listener {
    public:
        virtual ~Listener() = default;
        // Work is waiting for a later slice, or stopped waiting.
        virtual void recalculationDeferred(bool deferred) = 0;
        // A slice recomputed something: the session persists and announces it.
        virtual void sliceFinished(const formula::RecalcReport& report) = 0;
        // Script modules that failed to load.
        virtual void scriptErrors(const std::vector<std::string>& errors) = 0;
    };

    RecalcCoordinator(core::DocumentModel& model, formula::FormulaEngine& formulas, Listener& listener);

    // Call once after a document was created, loaded or replaced: forgets the
    // previous document and learns this one.
    void documentReplaced();

    // The events of one unit of work. Updates the graph and the schema flag
    // and recomputes what they made stale, synchronously up to the time
    // budget; the rest is deferred to slices.
    formula::RecalcReport process(const std::vector<core::DocumentChangeEvent>& events);

    // Recomputes every formula and query table (the manual "立即重新计算").
    formula::RecalcReport recalculateAll();

    // Does the next slice of deferred work; nullopt when nothing is pending.
    std::optional<formula::RecalcReport> continueSlice();

    bool hasPending() const { return !pending_.empty(); }
    // Drops the deferred work. What is left stays stale until the next edit
    // or recalculateAll().
    void cancel();

    void setAutoRecalc(bool enabled) { autoRecalc_ = enabled; }
    void setTimeBudget(std::chrono::milliseconds budget) { budget_ = budget; }
    std::chrono::milliseconds timeBudget() const { return budget_; }

    // The SQL engine must rebuild its schema before the next query runs.
    bool schemaDirty() const { return schemaDirty_; }
    void markSchemaDirty() { schemaDirty_ = true; }
    void schemaRefreshed() { schemaDirty_ = false; }

private:
    formula::RecalcReport run(const std::vector<core::CellKey>& seeds);

    core::DocumentModel& model_;
    formula::FormulaEngine& formulas_;
    Listener& listener_;
    // Grids and script names as last seen: their difference with the document
    // tells what a unit of work added or removed, whatever its events say.
    std::unordered_set<core::EntityId> grids_;
    std::vector<std::string> scriptNames_;
    std::vector<core::CellKey> pending_;
    bool autoRecalc_ = true;
    bool schemaDirty_ = true;
    std::chrono::milliseconds budget_{std::chrono::milliseconds{12}};
};

} // namespace ousia::app
