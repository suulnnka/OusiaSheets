#pragma once

#include "formula/graph/DependencyGraph.h"
#include "formula/runtime/FormulaRuntime.h"
#include "formula/transpiler/FormulaCompiler.h"

#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace ousia::core {
class QueryTable;
class Table;
}

namespace ousia::formula {

// Executes the SQL of a query table. The application installs it because the
// SQL engine lives outside this library.
class QueryRunner {
public:
    struct Run {
        bool ok = false;
        core::QueryResult result;
        // Message when the query failed.
        std::string error;
        // The grid columns the statement read.
        std::vector<GridColumnRef> sources;
    };

    virtual ~QueryRunner() = default;
    virtual Run run(const core::QueryTable& table) = 0;
};

struct EngineSettings {
    int jsTimeoutMs = 2000;
    std::size_t memoryLimitBytes = std::size_t{32} << 20;
    std::size_t stackSizeBytes = std::size_t{512} << 10;
};

// What one recalculation did.
struct RecalcReport {
    // Formula instances that received a new value.
    std::vector<core::CellKey> changedCells;
    // Query tables that received a new result or error.
    std::vector<core::EntityId> changedQueryTables;
    // Nodes that take part in a reference cycle (and their dependents).
    std::vector<core::CellKey> cycles;
    // Nodes still to do when the caller asked to stop early.
    std::vector<core::CellKey> pending;
    int evaluated = 0; // formulas computed
    int skipped = 0;   // dirty formulas cut off: nothing they read had changed
    int refreshed = 0; // query tables executed
    double elapsedMs = 0.0;
    bool cancelled = false;

    bool changedAnything() const { return !changedCells.empty() || !changedQueryTables.empty(); }
};

// What changed in the structure of a table (doc 04 section 3.2). It tells
// which formula instances can no longer trust their value.
struct StructureChange {
    // The rows new to the table, contiguous: every formula column computes
    // them, and the rows a row offset away read new neighbours.
    std::vector<core::EntityId> insertedRows;
    // Rows went away: what "the row above" is may differ anywhere.
    bool rowsRemoved = false;
    // Rows changed their place: the same.
    bool rowsReordered = false;
    // Columns came or went: an area of the table changed shape, and a
    // reference to one of them broke or heals.
    bool columnsChanged = false;
    // The table's options changed; whether that moved the header or footer
    // band is for the engine to find out.
    bool optionsChanged = false;
    // The header or footer count differs from the one the engine saw last:
    // which rows are data rows changed. Set by the engine, not the caller.
    bool bandsChanged = false;
};

// The JS hybrid formula engine of one document (doc 04): compilation, the
// dependency graph and incremental recalculation of column formulas, one data
// row at a time. It belongs to a single thread — the one that owns the
// document.
class FormulaEngine {
public:
    explicit FormulaEngine(core::DocumentModel& model, EngineSettings settings = {});
    ~FormulaEngine();

    FormulaEngine(const FormulaEngine&) = delete;
    FormulaEngine& operator=(const FormulaEngine&) = delete;

    // ---- compilation ----------------------------------------------------------------
    CompileResult compile(const Location& where, std::string_view source) const;
    std::string renderSource(const Location& where, const FormulaIr& ir) const;
    // Human-readable source of a column's formula as it reads right now.
    std::string renderSource(const core::ColumnKey& column) const;
    std::vector<PillSpan> pillSpans(const core::ColumnKey& column, std::string* renderedText = nullptr) const;
    FormulaIr shifted(const FormulaIr& ir, const core::ColumnKey& from, const core::ColumnKey& to) const;
    // The value each reference with a row offset of *ir* reads for the data
    // row at *where* (empty when it reaches past the table): what the editor
    // shows next to "余额$1".
    std::vector<std::pair<int, core::CellValue>> offsetValues(const Location& where, const FormulaIr& ir) const;

    // ---- registration ----------------------------------------------------------------
    // Makes the column a formula column: stores the source and the compiled
    // references and subscribes it. A lexical error is reported through
    // *error; the column still becomes a formula column and its data rows
    // show #SYNTAX!. The column's data rows are computed by the next run.
    bool setColumnFormula(const core::ColumnKey& column, std::string_view source, std::string* error);
    // The column is a data column again; its readers are recomputed by the
    // next run (the caller empties the data rows, which reports them).
    void clearColumnFormula(const core::ColumnKey& column);
    // Registers the formula columns of the table the way the model holds
    // them (loading, undo): columns without a formula are dropped from the
    // graph, the others subscribed.
    void syncTable(const core::Table& table);
    void syncTableById(core::EntityId tableId);
    // Registers every formula column and query table of the document again.
    void rebuildAll();
    // Rewrites the stored source of every formula column the way it reads
    // now — rows and columns moved, titles, tables and sheets were renamed —
    // reporting each column whose text changed.
    void refreshSources();

    // ---- what a change makes stale ---------------------------------------------------
    // The instances below are computed by the next run, whatever their inputs
    // did; until then they keep their value.
    void afterStructureChanged(core::EntityId tableId, const StructureChange& change);
    // Call right after a grid was removed from the document: everything that
    // read it is recomputed and turns into #REF!.
    void afterGridRemoved(core::EntityId gridId);
    // Call once a grid is (back) in the document: references to it may
    // resolve again, so whatever reads it is recomputed.
    void afterGridAdded(core::EntityId gridId);
    // The formula instances that call the user-defined function *name*.
    void afterCustomFunctionChanged(std::string_view name);
    // Recomputes every data row of the column (undo put old values back).
    void markStale(const core::ColumnKey& column);
    // Whether a change since the last run left something to compute: a run
    // with no edited cell still has work to do then.
    bool hasStaleWork() const
    {
        return !staleColumns_.empty() || !staleInstances_.empty() || !clearedCells_.empty();
    }
    void setQueryTable(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources);
    void removeQueryTable(core::EntityId queryTableId);
    // (Re)loads the user's function modules. Returns one line per module
    // that failed to load.
    std::vector<std::string> loadCustomFunctions();

    // ---- recalculation ---------------------------------------------------------------
    // Recomputes what the edited cells and the stale instances above made
    // out of date, in dependency order. *cancel* is polled between nodes;
    // returning true leaves the remaining nodes in RecalcReport::pending.
    RecalcReport recalc(const std::vector<core::CellKey>& edited, const std::function<bool()>& cancel = nullptr);
    // Recomputes every data row of every formula column and every query table.
    RecalcReport recalcAll(const std::function<bool()>& cancel = nullptr);
    // Free expression for the script library's quick test.
    std::optional<core::CellValue> evaluateExpression(const std::string& expression, std::string* error);
    // The value *source* would have as the formula of the column at *where*,
    // computed for the data row at *where* and forgotten: the preview of the
    // formula editor. Nothing is stored and no dependency is registered.
    std::optional<core::CellValue> preview(const Location& where, std::string_view source, std::string* error);

    // Formula columns that call the user-defined function *name*.
    std::vector<core::ColumnKey> dependentsOfCustomFunction(std::string_view name) const;

    EngineSettings& settings() { return settings_; }
    // Names a formula can call: the built-ins and the loaded user functions.
    std::vector<std::string> callableNames() const;
    const std::vector<std::string>& customFunctionNames() const { return customFunctionNames_; }
    const std::vector<std::string>& customModuleNames() const { return customModuleNames_; }

    void setQueryRunner(QueryRunner* runner) { queryRunner_ = runner; }

private:
    class Locator;

    // What refreshing a query table did.
    enum class QueryRefresh { NotRun, Unchanged, Changed, Cycle };

    RecalcReport run(const std::vector<core::CellKey>& edited, const std::function<bool()>& cancel);
    // Hands the limits of settings() to the sandbox when they changed.
    void syncSettings();
    // True when the instance's value changed.
    bool evaluateInstance(const core::CellKey& instance, const Location& where, const FormulaIr* ir,
        const core::CellValue& syntaxError, bool asCycle, RecalcReport& report);
    QueryRefresh refreshQueryTable(core::EntityId queryTableId, bool asCycle, RecalcReport& report);
    // Writes #SQL_CYCLE! unless it is already shown; true when that is news.
    bool markSqlCycle(core::EntityId queryTableId, RecalcReport& report);
    // Whether one of the query's source columns holds a formula that reads
    // the query itself.
    bool readsOwnReaders(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources) const;
    // #SYNTAX! with the reason a column's stored source does not compile.
    core::CellValue syntaxErrorOf(const core::Table& table, int colPos, const std::string& source) const;
    // Whether the column's formula has a reference that resolves to nothing.
    bool hasDanglingReference(const core::ColumnKey& column) const;
    // Recompute every data row of the column by the next run.
    void forceColumn(const core::ColumnKey& column);
    // Notes which formula columns have a reference that resolves to nothing;
    // with *force*, the columns whose reference just broke or healed are
    // recomputed by the next run.
    void trackDangling(bool force);
    // The formula columns that read an area of the grid, and the query tables
    // that read it.
    void forceReadersOf(core::EntityId gridId);
    // Notes the data rows of the table as they are now; a table without
    // formula columns is forgotten.
    void rememberDataRows(const core::Table& table);
    FormulaCompiler::Environment environment(const Location& where) const;
    // The column, and the data row to count references from (the first one).
    Location locationOf(const core::ColumnKey& column, int rowPos = -1) const;

    std::unique_ptr<Locator> locator_;
    core::DocumentModel& model_;
    DependencyGraph graph_;
    DocumentValueSource valueSource_;
    std::unique_ptr<FormulaRuntime> runtime_;
    std::unordered_map<core::EntityId, std::vector<GridColumnRef>> querySources_;
    std::vector<std::string> customFunctionNames_;
    std::vector<std::string> customModuleNames_;
    // Formula columns with a reference that resolves to nothing right now;
    // they are recomputed whenever the structure changes, in case it heals.
    std::unordered_set<core::ColumnKey, core::ColumnKey::Hash> dangling_;
    // The header and footer count of each table with formulas, as last seen:
    // a change turns other rows into data rows.
    std::unordered_map<core::EntityId, std::pair<int, int>> bands_;
    // The data rows of each table with formulas as last seen: what a change
    // to the table turned into data rows, and what it turned into band rows.
    std::unordered_map<core::EntityId, std::vector<core::EntityId>> dataRows_;
    // Stale since the last run: whole columns and single instances.
    std::unordered_set<core::ColumnKey, core::ColumnKey::Hash> staleColumns_;
    std::vector<core::CellKey> staleInstances_;
    // Data rows whose value a formula owned and lost — a cleared formula
    // column, a row that became a band row: emptied, and edits the next run
    // starts from.
    std::vector<core::CellKey> clearedCells_;
    QueryRunner* queryRunner_ = nullptr;
    EngineSettings settings_;
    EngineSettings applied_;
};

} // namespace ousia::formula
