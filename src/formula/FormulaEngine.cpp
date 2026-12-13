#include "formula/FormulaEngine.h"

#include "core/model/Document.h"
#include "core/value/InputParser.h"
#include "core/model/Grid.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/types/ErrorCode.h"
#include "core/util/Text.h"

#include <algorithm>
#include <chrono>
#include <unordered_map>
#include <unordered_set>

namespace ousia::formula {

namespace {

using CellSet = std::unordered_set<core::CellKey, core::CellKey::Hash>;
template <typename T>
using CellMap = std::unordered_map<core::CellKey, T, core::CellKey::Hash>;

bool sameResult(const core::QueryResult& a, const core::QueryResult& b)
{
    return a.columns == b.columns && a.rows == b.rows;
}

} // namespace

// Resolves grids for the dependency graph.
class FormulaEngine::Locator : public GridLocator {
public:
    explicit Locator(core::DocumentModel& model) : model_(model) {}

    const core::Grid* gridById(core::EntityId id) const override { return model_.gridById(id); }

private:
    core::DocumentModel& model_;
};

FormulaEngine::FormulaEngine(core::DocumentModel& model, EngineSettings settings)
    : locator_(std::make_unique<Locator>(model))
    , model_(model)
    , graph_(*locator_)
    , valueSource_(model)
{
    settings_ = settings;
    applied_ = settings;
    RuntimeSettings runtimeSettings;
    runtimeSettings.timeoutMs = settings_.jsTimeoutMs;
    runtimeSettings.memoryLimitBytes = settings_.memoryLimitBytes;
    runtimeSettings.stackSizeBytes = settings_.stackSizeBytes;
    runtime_ = std::make_unique<FormulaRuntime>(valueSource_, runtimeSettings);
}

FormulaEngine::~FormulaEngine() = default;

// ---------------------------------------------------------------------------------------------
// Compilation
// ---------------------------------------------------------------------------------------------

FormulaCompiler::Environment FormulaEngine::environment(const Location& where) const
{
    FormulaCompiler::Environment env;
    env.document = &model_;
    env.where = where;
    env.customFunctions = customFunctionNames_;
    env.customModules = customModuleNames_;
    return env;
}

CompileResult FormulaEngine::compile(const Location& where, std::string_view source) const
{
    return FormulaCompiler::compile(source, environment(where));
}

std::string FormulaEngine::renderSource(const Location& where, const FormulaIr& ir) const
{
    return FormulaCompiler::renderSource(model_, ir, where);
}

namespace {

// Location of a formula cell, or nullopt when it no longer exists.
std::optional<Location> locate(core::DocumentModel& model, const core::CellKey& key, const core::Cell*& cell)
{
    cell = nullptr;
    core::Table* table = model.tableById(key.tableId);
    if (table == nullptr) {
        return std::nullopt;
    }
    cell = table->cell(key.rowId, key.colId);
    const int rowPos = table->rowPos(key.rowId);
    const int colPos = table->colPos(key.colId);
    if (cell == nullptr || rowPos < 0 || colPos < 0) {
        return std::nullopt;
    }
    return Location{key.tableId, rowPos, colPos};
}

} // namespace

std::string FormulaEngine::renderSource(const core::CellKey& key) const
{
    const core::Cell* cell = nullptr;
    const auto where = locate(model_, key, cell);
    const auto ir = FormulaIr::parse(cell != nullptr ? cell->formulaIr : std::string_view());
    return where.has_value() && ir.has_value() ? renderSource(*where, *ir) : std::string();
}

std::vector<PillSpan> FormulaEngine::pillSpans(const core::CellKey& key, std::string* renderedText) const
{
    const core::Cell* cell = nullptr;
    const auto where = locate(model_, key, cell);
    const auto ir = FormulaIr::parse(cell != nullptr ? cell->formulaIr : std::string_view());
    return where.has_value() && ir.has_value() ? FormulaCompiler::pillSpans(model_, *ir, *where, renderedText)
                                                : std::vector<PillSpan>{};
}

FormulaIr FormulaEngine::shifted(const FormulaIr& ir, const Location& from, const Location& to) const
{
    return FormulaCompiler::shifted(model_, ir, from, to);
}

// ---------------------------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------------------------

bool FormulaEngine::setFormula(const core::CellKey& key, std::string_view source, std::string* error)
{
    // The cell itself may still be unwritten (the store is sparse); only its
    // row and column have to exist.
    const core::Table* table = model_.tableById(key.tableId);
    const int rowPos = table != nullptr ? table->rowPos(key.rowId) : -1;
    const int colPos = table != nullptr ? table->colPos(key.colId) : -1;
    if (rowPos < 0 || colPos < 0) {
        if (error != nullptr) {
            *error = "单元格不存在";
        }
        return false;
    }
    const Location where{key.tableId, rowPos, colPos};
    const CompileResult compiled = compile(where, source);
    core::Cell& target = model_.cellAt(key.tableId, key.rowId, key.colId);
    target.value = core::CellValue::formula();
    target.formula = std::string(core::trim(source));

    if (!compiled.ok) {
        // A broken formula is kept so that the user can fix it in place.
        target.formulaIr.clear();
        target.cached = core::CellValue::error(core::ErrorCode::Syntax, compiled.error);
        graph_.removeFormula(key);
        if (error != nullptr) {
            *error = compiled.error;
        }
        return false;
    }
    target.formulaIr = compiled.ir.serialize();
    // The previous result stays until the recalculation replaces it, so that
    // a formula edited without changing its value does not wake its dependents.
    graph_.setFormula(key, compiled.ir);
    return true;
}

void FormulaEngine::registerCell(const core::CellKey& key)
{
    core::Table* table = model_.tableById(key.tableId);
    const core::Cell* cell = table != nullptr ? table->cell(key.rowId, key.colId) : nullptr;
    const auto ir = cell != nullptr && cell->isFormula() ? FormulaIr::parse(cell->formulaIr) : std::nullopt;
    if (ir.has_value()) {
        graph_.setFormula(key, *ir);
    } else {
        graph_.removeFormula(key);
    }
}

void FormulaEngine::unregisterCell(const core::CellKey& key)
{
    graph_.removeFormula(key);
}

std::vector<core::CellKey> FormulaEngine::promoteTextFormulas(core::Table& table)
{
    std::vector<core::CellKey> promoted;
    for (const core::Table::Row& row : table.rows) {
        for (const auto& [colId, cell] : row.cells) {
            if (cell.isFormula() || cell.value.type() != core::CellValueType::String) {
                continue;
            }
            const std::optional<std::string> source = core::formulaSourceOf(cell.value.text());
            if (!source.has_value()) {
                continue;
            }
            const core::CellKey key{table.id(), row.id, colId};
            std::string error;
            if (setFormula(key, *source, &error)) {
                promoted.push_back(key);
            }
        }
    }
    return promoted;
}

void FormulaEngine::rebuildAll()
{
    graph_.clear();
    for (core::Grid* grid : model_.grids()) {
        auto* table = dynamic_cast<core::Table*>(grid);
        if (table == nullptr) {
            continue;
        }
        for (const auto& row : table->rows) {
            for (const auto& [colId, cell] : row.cells) {
                if (cell.isFormula()) {
                    registerCell(core::CellKey{table->id(), row.id, colId});
                }
            }
        }
    }
    for (const auto& [queryTableId, sources] : querySources_) {
        if (model_.queryTableById(queryTableId) != nullptr) {
            graph_.setQueryTable(queryTableId, sources);
        }
    }
}

RecalcReport FormulaEngine::afterStructureChanged(core::EntityId gridId)
{
    graph_.refreshGrid(gridId);
    const std::vector<core::CellKey> seeds = graph_.dependentsOfGrid(gridId);

    // The displayed source follows the new row and column numbers.
    for (const auto& key : seeds) {
        const core::Cell* cell = nullptr;
        const auto where = locate(model_, key, cell);
        if (!where.has_value() || cell == nullptr || !graph_.hasFormula(key)) {
            continue;
        }
        if (const auto ir = FormulaIr::parse(cell->formulaIr); ir.has_value()) {
            const std::string text = renderSource(*where, *ir);
            if (text != cell->formula) {
                model_.cellAt(key.tableId, key.rowId, key.colId).formula = text;
            }
        }
    }
    return run(seeds, nullptr);
}

RecalcReport FormulaEngine::afterGridRemoved(core::EntityId gridId)
{
    // Everything that read the grid is recomputed without it (#REF!); the
    // grid's own formulas simply drop out of the graph.
    const std::vector<core::CellKey> seeds = graph_.dependentsOfGrid(gridId);
    graph_.removeGrid(gridId);
    querySources_.erase(gridId);
    return run(seeds, nullptr);
}

void FormulaEngine::setQueryTable(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources)
{
    querySources_[queryTableId] = sources;
    graph_.setQueryTable(queryTableId, sources);
}

void FormulaEngine::removeQueryTable(core::EntityId queryTableId)
{
    graph_.removeQueryTable(queryTableId);
    querySources_.erase(queryTableId);
}

std::vector<std::string> FormulaEngine::loadCustomFunctions()
{
    const FormulaRuntime::ScriptLoadResult loaded = runtime_->loadCustomFunctions(model_.customFunctions());
    customFunctionNames_ = loaded.functionNames;
    customModuleNames_ = loaded.moduleNames;
    return loaded.errors;
}

RecalcReport FormulaEngine::afterCustomFunctionChanged(std::string_view name)
{
    return run(graph_.dependentsOfCustomFunction(name), nullptr);
}

// ---------------------------------------------------------------------------------------------
// Recalculation
// ---------------------------------------------------------------------------------------------

namespace {

// Nodes that read *node* directly.
std::vector<core::CellKey> consumersOf(const DependencyGraph& graph, const core::CellKey& node)
{
    // A query table is a pseudo cell (row 0 / column 0): every formula that
    // reads any part of it counts as its consumer.
    return graph.isQueryTable(node) ? graph.dependentsOfGrid(node.tableId) : graph.dependentsOf(node);
}

} // namespace

void FormulaEngine::syncSettings()
{
    if (applied_.jsTimeoutMs == settings_.jsTimeoutMs && applied_.memoryLimitBytes == settings_.memoryLimitBytes
        && applied_.stackSizeBytes == settings_.stackSizeBytes) {
        return;
    }
    runtime_->settings().timeoutMs = settings_.jsTimeoutMs;
    runtime_->applyLimits(settings_.memoryLimitBytes, settings_.stackSizeBytes);
    applied_ = settings_;
}

bool FormulaEngine::evaluateCell(const core::CellKey& key, bool asCycle, RecalcReport& report)
{
    syncSettings();
    const core::Cell* cell = nullptr;
    const auto where = locate(model_, key, cell);
    if (!where.has_value() || cell == nullptr || !cell->isFormula()) {
        graph_.removeFormula(key);
        return false;
    }
    core::CellValue next;
    if (asCycle) {
        next = core::CellValue::error(core::ErrorCode::Cycle, "循环引用");
    } else if (const auto ir = FormulaIr::parse(cell->formulaIr); ir.has_value()) {
        next = runtime_->evaluate(*ir, *where).value;
    } else {
        next = core::CellValue::error(core::ErrorCode::Syntax, "公式无法解析");
    }
    if (next == cell->cached) {
        return false;
    }
    model_.cellAt(key.tableId, key.rowId, key.colId).cached = std::move(next);
    report.changedCells.push_back(key);
    return true;
}

bool FormulaEngine::markSqlCycle(core::EntityId queryTableId, RecalcReport& report)
{
    const core::QueryTable* table = model_.queryTableById(queryTableId);
    if (table == nullptr || table->lastError == std::string(core::errorLabel(core::ErrorCode::SqlCycle))) {
        return false;
    }
    model_.setQueryError(queryTableId, std::string(core::errorLabel(core::ErrorCode::SqlCycle)));
    report.changedQueryTables.push_back(queryTableId);
    return true;
}

bool FormulaEngine::readsOwnReaders(core::EntityId queryTableId, const std::vector<GridColumnRef>& sources) const
{
    for (const core::CellKey& reader : graph_.dependentsOfGrid(queryTableId)) {
        if (graph_.isQueryTable(reader)) {
            continue;
        }
        for (const GridColumnRef& source : sources) {
            if (reader.tableId == source.gridId && (source.colId == core::kInvalidId || source.colId == reader.colId)) {
                return true;
            }
        }
    }
    return false;
}

FormulaEngine::QueryRefresh FormulaEngine::refreshQueryTable(
    core::EntityId queryTableId, bool asCycle, RecalcReport& report)
{
    core::QueryTable* table = model_.queryTableById(queryTableId);
    if (table == nullptr) {
        removeQueryTable(queryTableId);
        return QueryRefresh::NotRun;
    }
    if (asCycle) {
        // The query reads a table which in turn reads the query: it can never
        // settle. Its sources stay registered so that the next edit of a
        // source cell gives it another chance.
        return markSqlCycle(queryTableId, report) ? QueryRefresh::Changed : QueryRefresh::Unchanged;
    }
    if (queryRunner_ == nullptr) {
        return QueryRefresh::NotRun;
    }
    const QueryRunner::Run run = queryRunner_->run(*table);
    setQueryTable(queryTableId, run.sources);
    // The sources are only known now. A query that reads a cell which reads
    // the query is caught on its very first run.
    if (readsOwnReaders(queryTableId, run.sources)) {
        markSqlCycle(queryTableId, report);
        return QueryRefresh::Cycle;
    }
    if (!run.ok) {
        if (table->lastError != run.error) {
            model_.setQueryError(queryTableId, run.error);
            report.changedQueryTables.push_back(queryTableId);
            return QueryRefresh::Changed;
        }
        return QueryRefresh::Unchanged;
    }
    if (table->lastError.empty() && sameResult(table->result, run.result)) {
        return QueryRefresh::Unchanged;
    }
    model_.setQueryResult(queryTableId, run.result);
    report.changedQueryTables.push_back(queryTableId);
    return QueryRefresh::Changed;
}

RecalcReport FormulaEngine::run(const std::vector<core::CellKey>& seeds, const std::function<bool()>& cancel)
{
    RecalcReport report;
    const auto start = std::chrono::steady_clock::now();

    // 1. The dirty closure: the seeds plus everything that reads them,
    //    directly or through other formulas.
    CellSet dirty(seeds.begin(), seeds.end());
    std::vector<core::CellKey> order(dirty.begin(), dirty.end());
    for (std::size_t i = 0; i < order.size(); ++i) {
        for (const auto& consumer : consumersOf(graph_, order[i])) {
            if (dirty.insert(consumer).second) {
                order.push_back(consumer);
            }
        }
    }

    // 2. The edges inside the dirty set give each node its indegree.
    CellMap<int> indegree;
    CellMap<std::vector<core::CellKey>> consumers;
    for (const auto& node : order) {
        for (const auto& consumer : consumersOf(graph_, node)) {
            if (dirty.count(consumer) == 0) {
                continue;
            }
            consumers[node].push_back(consumer);
            ++indegree[consumer];
        }
    }

    // 3. Kahn's algorithm: a node runs once all of its dirty inputs are done.
    std::vector<core::CellKey> ready;
    for (const auto& node : order) {
        if (indegree[node] == 0) {
            ready.push_back(node);
        }
    }
    const CellSet seedSet(seeds.begin(), seeds.end());
    CellMap<int> changedInputs;
    CellSet done;
    // Nodes downstream of a query caught in an SQL cycle: they are left for
    // step 4, like the nodes Kahn's algorithm could not order.
    CellSet poisoned;
    while (!ready.empty()) {
        const core::CellKey node = ready.back();
        ready.pop_back();
        if (cancel && cancel()) {
            report.cancelled = true;
            break;
        }
        if (poisoned.count(node) != 0) {
            for (const auto& consumer : consumers[node]) {
                poisoned.insert(consumer);
            }
            continue;
        }
        done.insert(node);

        // Value-equality cutoff (doc 04 section 5.2): a node is only
        // recomputed when one of its dirty inputs actually changed, when it
        // is volatile, or when it was edited itself.
        const bool edited = seedSet.count(node) != 0;
        bool changed = true;
        bool opensCycle = false;
        if (graph_.isQueryTable(node)) {
            changed = false;
            if (changedInputs[node] > 0 || edited) {
                const QueryRefresh refresh = refreshQueryTable(node.tableId, false, report);
                if (refresh != QueryRefresh::NotRun) {
                    ++report.refreshed;
                }
                changed = refresh == QueryRefresh::Changed;
                opensCycle = refresh == QueryRefresh::Cycle;
            }
        } else if (graph_.hasFormula(node)) {
            bool needed = changedInputs[node] > 0 || edited;
            if (!needed) {
                const core::Cell* cell = nullptr;
                locate(model_, node, cell);
                needed = cell != nullptr && FormulaIr::parse(cell->formulaIr).value_or(FormulaIr{}).usesVolatile;
            }
            if (needed) {
                changed = evaluateCell(node, false, report);
                ++report.evaluated;
            } else {
                changed = false;
                ++report.skipped;
            }
        }
        if (changed) {
            for (const auto& consumer : consumers[node]) {
                ++changedInputs[consumer];
            }
        }
        for (const auto& consumer : consumers[node]) {
            if (--indegree[consumer] == 0) {
                ready.push_back(consumer);
            }
            if (opensCycle) {
                // The query is part of the loop, its readers hang from it.
                report.cycles.push_back(node);
                poisoned.insert(consumer);
            }
        }
    }

    // 4. Whatever never became ready sits on a reference cycle, or depends
    //    on one. With a cancelled run it is simply left for the next one.
    for (const auto& node : order) {
        if (done.count(node) != 0) {
            continue;
        }
        if (report.cancelled) {
            report.pending.push_back(node);
            continue;
        }
        report.cycles.push_back(node);
        if (graph_.isQueryTable(node)) {
            refreshQueryTable(node.tableId, true, report);
        } else if (graph_.hasFormula(node)) {
            evaluateCell(node, true, report);
        }
    }

    report.elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return report;
}

RecalcReport FormulaEngine::recalc(const std::vector<core::CellKey>& edited, const std::function<bool()>& cancel)
{
    return run(edited, cancel);
}

RecalcReport FormulaEngine::recalcAll(const std::function<bool()>& cancel)
{
    std::vector<core::CellKey> seeds = graph_.formulaCells(core::kInvalidId);
    for (const core::EntityId queryTableId : graph_.queryTables()) {
        seeds.push_back(queryTableNode(queryTableId));
    }
    return run(seeds, cancel);
}

std::optional<core::CellValue> FormulaEngine::evaluateExpression(const std::string& expression, std::string* error)
{
    // A free expression has no cell of its own: an unqualified reference has
    // nothing to resolve against, while a table named in it still has.
    return preview(Location{}, expression, error);
}

std::optional<core::CellValue> FormulaEngine::preview(const Location& where, std::string_view source, std::string* error)
{
    syncSettings();
    const CompileResult compiled = compile(where, source);
    if (!compiled.ok) {
        if (error != nullptr) {
            *error = compiled.error;
        }
        return std::nullopt;
    }
    const core::CellValue value = runtime_->evaluate(compiled.ir, where).value;
    if (value.isError()) {
        if (error != nullptr) {
            *error = core::formatError(value.errorCode(), value.errorMessage());
        }
        return std::nullopt;
    }
    if (error != nullptr) {
        error->clear();
    }
    return value;
}

std::vector<core::CellKey> FormulaEngine::dependentsOfCustomFunction(std::string_view name) const
{
    return graph_.dependentsOfCustomFunction(name);
}

std::vector<std::string> FormulaEngine::callableNames() const
{
    std::vector<std::string> names;
    // "__iferror" and friends are plumbing the transpiler emits.
    for (const std::string& name : FormulaRuntime::builtinNames()) {
        if (!name.starts_with("__")) {
            names.push_back(name);
        }
    }
    names.insert(names.end(), customFunctionNames_.begin(), customFunctionNames_.end());
    return names;
}

} // namespace ousia::formula
