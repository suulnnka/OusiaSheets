#pragma once

#include "formula/graph/DependencyGraph.h"
#include "formula/runtime/FormulaRuntime.h"
#include "formula/transpiler/FormulaCompiler.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ousia::core {
class QueryTable;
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
    // Formula cells that received a new value.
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

// The JS hybrid formula engine of one document (doc 04): compilation, the
// dependency graph and incremental recalculation. It belongs to a single
// thread — the one that owns the document.
class FormulaEngine {
public:
    explicit FormulaEngine(core::DocumentModel& model, EngineSettings settings = {});
    ~FormulaEngine();

    FormulaEngine(const FormulaEngine&) = delete;
    FormulaEngine& operator=(const FormulaEngine&) = delete;

    // ---- compilation ----------------------------------------------------------------
    CompileResult compile(const Location& where, std::string_view source) const;
    std::string renderSource(const Location& where, const FormulaIr& ir) const;
    // Human-readable source of a stored formula as it reads right now.
    std::string renderSource(const core::CellKey& cell) const;
    std::vector<PillSpan> pillSpans(const core::CellKey& cell, std::string* renderedText = nullptr) const;
    FormulaIr shifted(const FormulaIr& ir, const Location& from, const Location& to) const;

    // ---- registration ----------------------------------------------------------------
    // Makes *cell* a formula: stores the source and the compiled references
    // and registers its dependencies. A lexical error is reported through
    // *error; the cell still becomes a formula and shows #SYNTAX!.
    bool setFormula(const core::CellKey& cell, std::string_view source, std::string* error);
    // Registers a cell that already carries a formula (loading, undo).
    void registerCell(const core::CellKey& cell);
    // A delimited import writes "=…" as text; the cells of *table* whose text
    // reads that way become formulas, as if it had been typed into them.
    // Returns the keys of those that compile; the rest show #SYNTAX!.
    std::vector<core::CellKey> promoteTextFormulas(core::Table& table);
    // The cell is no longer a formula.
    void unregisterCell(const core::CellKey& cell);
    // Registers every formula cell and query table of the document again.
    void rebuildAll();
    // Rows or columns of a grid were inserted, removed, moved or resized:
    // re-subscribes the dependents, rewrites their displayed source and
    // recomputes them.
    RecalcReport afterStructureChanged(core::EntityId gridId);
    // Call right after a grid was removed from the document: everything
    // that read it is recomputed and turns into #REF!.
    RecalcReport afterGridRemoved(core::EntityId gridId);
    void setQueryTable(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources);
    void removeQueryTable(core::EntityId queryTableId);
    // (Re)loads the user's function modules. Returns one line per module
    // that failed to load.
    std::vector<std::string> loadCustomFunctions();
    // Recomputes the formulas that call the user-defined function *name*.
    RecalcReport afterCustomFunctionChanged(std::string_view name);

    // ---- recalculation ---------------------------------------------------------------
    // Recomputes everything that depends on the edited cells, in dependency
    // order. *cancel* is polled between nodes; returning true leaves the
    // remaining nodes in RecalcReport::pending.
    RecalcReport recalc(const std::vector<core::CellKey>& edited, const std::function<bool()>& cancel = nullptr);
    // Recomputes every formula and query table of the document.
    RecalcReport recalcAll(const std::function<bool()>& cancel = nullptr);
    // Free expression for the script library's quick test.
    std::optional<core::CellValue> evaluateExpression(const std::string& expression, std::string* error);
    // The value *source* would have as a formula of the cell at *where*,
    // computed and forgotten: the preview of the formula editor. Nothing is
    // stored and no dependency is registered.
    std::optional<core::CellValue> preview(const Location& where, std::string_view source, std::string* error);

    // Formula cells that call the user-defined function *name*.
    std::vector<core::CellKey> dependentsOfCustomFunction(std::string_view name) const;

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

    RecalcReport run(const std::vector<core::CellKey>& seeds, const std::function<bool()>& cancel);
    // Hands the limits of settings() to the sandbox when they changed.
    void syncSettings();
    // Returns true when the cell's value changed.
    bool evaluateCell(const core::CellKey& cell, bool asCycle, RecalcReport& report);
    QueryRefresh refreshQueryTable(core::EntityId queryTableId, bool asCycle, RecalcReport& report);
    // Writes #SQL_CYCLE! unless it is already shown; true when that is news.
    bool markSqlCycle(core::EntityId queryTableId, RecalcReport& report);
    // Whether one of the query's source columns holds a formula that reads
    // the query itself.
    bool readsOwnReaders(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources) const;
    FormulaCompiler::Environment environment(const Location& where) const;
    std::unique_ptr<Locator> locator_;
    core::DocumentModel& model_;
    DependencyGraph graph_;
    DocumentValueSource valueSource_;
    std::unique_ptr<FormulaRuntime> runtime_;
    std::unordered_map<core::EntityId, std::vector<GridColumnRef>> querySources_;
    std::vector<std::string> customFunctionNames_;
    std::vector<std::string> customModuleNames_;
    QueryRunner* queryRunner_ = nullptr;
    EngineSettings settings_;
    EngineSettings applied_;
};

} // namespace ousia::formula
