#include "formula/FormulaEngine.h"

#include "core/model/Document.h"
#include "core/model/Grid.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/types/ErrorCode.h"
#include "core/util/Text.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ousia::formula {

namespace {

using CellSet = std::unordered_set<core::CellKey, core::CellKey::Hash>;
using ColumnSet = std::unordered_set<core::ColumnKey, core::ColumnKey::Hash>;
template <typename T>
using CellMap = std::unordered_map<core::CellKey, T, core::CellKey::Hash>;
template <typename T>
using ColumnMap = std::unordered_map<core::ColumnKey, T, core::ColumnKey::Hash>;

constexpr std::size_t kNoGroup = static_cast<std::size_t>(-1);

bool sameResult(const core::QueryResult& a, const core::QueryResult& b)
{
    return a.columns == b.columns && a.rows == b.rows;
}

bool isQueryNode(const core::CellKey& node)
{
    return node.rowId == 0 && node.colId == 0;
}

// Every data row of a formula column, or the one node of a query table.
void appendInstances(const core::DocumentModel& model, const DependencyGraph& graph, const core::ColumnKey& column,
    std::vector<core::CellKey>& out)
{
    if (isQueryTableNode(column)) {
        out.push_back(queryTableNodeKey(column.tableId));
        return;
    }
    const core::Table* table = model.tableById(column.tableId);
    if (table == nullptr || !graph.hasFormula(column)) {
        return;
    }
    const int first = table->firstBodyRow();
    for (int row = first; row < first + table->bodyRowCount(); ++row) {
        out.push_back(core::CellKey{column.tableId, table->rowIdAt(row), column.colId});
    }
}

// The data rows of the table, in order.
std::vector<core::EntityId> dataRowIds(const core::Table& table)
{
    std::vector<core::EntityId> rows;
    const int first = table.firstBodyRow();
    rows.reserve(static_cast<std::size_t>(table.bodyRowCount()));
    for (int row = first; row < first + table.bodyRowCount(); ++row) {
        rows.push_back(table.rowIdAt(row));
    }
    return rows;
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
    env.globalNames = &FormulaRuntime::globalNames();
    return env;
}

CompileResult FormulaEngine::compile(const Location& where, std::string_view source) const
{
    CompileResult compiled = FormulaCompiler::compile(source, environment(where));
    if (!compiled.ok) {
        return compiled;
    }
    // The references resolved; the JavaScript around them has to parse as
    // well. The formula and its references stay in the result, so that the
    // editor keeps colouring what is right while it shows what is not.
    if (const core::CellValue syntax = runtime_->syntaxErrorOf(compiled.ir); syntax.isError()) {
        compiled.ok = false;
        compiled.error = core::formatError(syntax.errorCode(), syntax.errorMessage());
    }
    return compiled;
}

// Where a column's formula lives: the column, and a data row to count from.
Location FormulaEngine::locationOf(const core::ColumnKey& column, int rowPos) const
{
    const core::Table* table = model_.tableById(column.tableId);
    if (table == nullptr) {
        return Location{};
    }
    if (rowPos < 0) {
        rowPos = table->firstBodyRow();
    }
    return Location{column.tableId, rowPos, table->colPos(column.colId)};
}

std::string FormulaEngine::renderSource(const Location& where, const FormulaIr& ir) const
{
    return FormulaCompiler::renderSource(model_, ir, where, FormulaRuntime::globalNames());
}

std::string FormulaEngine::renderSource(const core::ColumnKey& column) const
{
    const core::Table* table = model_.tableById(column.tableId);
    const core::Table::Column* stored = table != nullptr ? table->column(column.colId) : nullptr;
    const auto ir = FormulaIr::parse(stored != nullptr ? stored->formulaIr : std::string_view());
    return ir.has_value() ? renderSource(locationOf(column), *ir) : std::string();
}

std::vector<PillSpan> FormulaEngine::pillSpans(const core::ColumnKey& column, std::string* renderedText) const
{
    const core::Table* table = model_.tableById(column.tableId);
    const core::Table::Column* stored = table != nullptr ? table->column(column.colId) : nullptr;
    const auto ir = FormulaIr::parse(stored != nullptr ? stored->formulaIr : std::string_view());
    return ir.has_value()
        ? FormulaCompiler::pillSpans(model_, *ir, locationOf(column), FormulaRuntime::globalNames(), renderedText)
        : std::vector<PillSpan>{};
}

FormulaIr FormulaEngine::shifted(const FormulaIr& ir, const core::ColumnKey& from, const core::ColumnKey& to) const
{
    return FormulaCompiler::shifted(model_, ir, from, to);
}

std::vector<std::pair<int, core::CellValue>> FormulaEngine::offsetValues(const Location& where, const FormulaIr& ir) const
{
    std::vector<std::pair<int, core::CellValue>> out;
    for (const RefSlot& ref : ir.refs) {
        if (ref.kind != RefSlot::Kind::ColRel || ref.rowDelta == 0) {
            continue;
        }
        const core::Grid* grid = model_.gridById(ref.tableId);
        const auto bounds = grid != nullptr ? FormulaCompiler::resolveReference(*grid, ref, where.rowPos) : std::nullopt;
        // Past the first or last data row the formula reads null.
        if (bounds.has_value() && !bounds->isEmpty()) {
            out.emplace_back(ref.slot, grid->valueAt(bounds->row1, bounds->col1));
        } else {
            out.emplace_back(ref.slot, core::CellValue{});
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------------------------

void FormulaEngine::forceColumn(const core::ColumnKey& column)
{
    staleColumns_.insert(column);
}

void FormulaEngine::markStale(const core::ColumnKey& column)
{
    forceColumn(column);
}

bool FormulaEngine::hasDanglingReference(const core::ColumnKey& column) const
{
    const DependencyGraph::Node* node = graph_.node(column);
    if (node == nullptr || node->isQueryTable) {
        return false;
    }
    for (const RefSlot& ref : node->refs) {
        if (!FormulaCompiler::resolveReference(model_, ref, Location{}).has_value()) {
            return true;
        }
    }
    return false;
}

// Notes which formula columns have a reference that resolves to nothing.
// With *force*, the columns whose reference just broke — or healed since the
// last look — are recomputed by the next run: they show #REF!, or stop doing so.
void FormulaEngine::trackDangling(bool force)
{
    for (const core::ColumnKey& column : graph_.formulaColumns()) {
        const bool now = hasDanglingReference(column);
        if (force && (now || dangling_.count(column) != 0)) {
            forceColumn(column);
        }
        if (now) {
            dangling_.insert(column);
        } else {
            dangling_.erase(column);
        }
    }
}

bool FormulaEngine::setColumnFormula(const core::ColumnKey& column, std::string_view source, std::string* error)
{
    const core::Table* table = model_.tableById(column.tableId);
    if (table == nullptr || table->colPos(column.colId) < 0) {
        if (error != nullptr) {
            *error = "列不存在";
        }
        return false;
    }
    const CompileResult compiled = compile(locationOf(column), source);
    const std::string trimmed(core::trim(source));
    if (compiled.ok) {
        model_.setColumnFormula(column.tableId, column.colId, trimmed, compiled.ir.serialize());
        graph_.setFormula(column, compiled.ir);
    } else {
        // A broken formula is kept so that the user can fix it in place: the
        // data rows of the column show #SYNTAX! with the reason.
        model_.setColumnFormula(column.tableId, column.colId, trimmed, std::string());
        graph_.setFormula(column, FormulaIr{});
        if (error != nullptr) {
            *error = compiled.error;
        }
    }
    if (hasDanglingReference(column)) {
        dangling_.insert(column);
    } else {
        dangling_.erase(column);
    }
    // The table has a formula column from now on: its data rows are watched.
    if (core::Table* live = model_.tableById(column.tableId)) {
        rememberDataRows(*live);
    }
    forceColumn(column);
    return compiled.ok;
}

void FormulaEngine::clearColumnFormula(const core::ColumnKey& column)
{
    graph_.removeFormula(column);
    dangling_.erase(column);
    staleColumns_.erase(column);
    model_.setColumnFormula(column.tableId, column.colId, std::string(), std::string());
    // What the column computed is not data the user entered: the data rows
    // are emptied, and reported, so that everything reading them recomputes
    // by the next run — whether or not the caller passes them to it.
    if (core::Table* table = model_.tableById(column.tableId)) {
        const std::vector<core::CellKey> emptied = table->clearColumnValues(column.colId);
        model_.noteCells(column.tableId, emptied);
        clearedCells_.insert(clearedCells_.end(), emptied.begin(), emptied.end());
    }
}

void FormulaEngine::syncTable(const core::Table& table)
{
    bands_[table.id()] = {table.headerRows(), table.footerRows()};
    rememberDataRows(table);
    for (const core::ColumnKey& column : graph_.formulaColumns(table.id())) {
        const core::Table::Column* stored = table.column(column.colId);
        if (stored == nullptr || !stored->isFormula()) {
            graph_.removeFormula(column);
            dangling_.erase(column);
        }
    }
    for (const core::Table::Column& stored : table.cols) {
        if (stored.isFormula()) {
            const core::ColumnKey column{table.id(), stored.id};
            // A column new to the graph — a table that arrived, a formula that
            // came back by undo — is computed by the next run, whatever values
            // its data rows happen to hold.
            const bool fresh = !graph_.hasFormula(column);
            // A source that does not compile is registered without references.
            graph_.setFormula(column, FormulaIr::parse(stored.formulaIr).value_or(FormulaIr{}));
            if (fresh) {
                forceColumn(column);
            }
        }
    }
}

void FormulaEngine::syncTableById(core::EntityId tableId)
{
    if (const core::Table* table = model_.tableById(tableId)) {
        syncTable(*table);
    }
}

void FormulaEngine::rebuildAll()
{
    graph_.clear();
    dangling_.clear();
    dataRows_.clear();
    for (core::Grid* grid : model_.grids()) {
        if (const auto* table = dynamic_cast<const core::Table*>(grid)) {
            syncTable(*table);
        }
    }
    for (const auto& [queryTableId, sources] : querySources_) {
        if (model_.queryTableById(queryTableId) != nullptr) {
            graph_.setQueryTable(queryTableId, sources);
        }
    }
    trackDangling(false);
}

void FormulaEngine::refreshSources()
{
    for (const core::ColumnKey& column : graph_.formulaColumns()) {
        const core::Table* table = model_.tableById(column.tableId);
        const core::Table::Column* stored = table != nullptr ? table->column(column.colId) : nullptr;
        const auto ir = stored != nullptr ? FormulaIr::parse(stored->formulaIr) : std::nullopt;
        if (!ir.has_value()) {
            continue;
        }
        const std::string text = renderSource(locationOf(column), *ir);
        if (text != stored->formulaSource) {
            model_.setColumnFormula(column.tableId, column.colId, text, stored->formulaIr);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// What a change makes stale
// ---------------------------------------------------------------------------------------------

// The formula columns that read an area of the grid — its shape changed —
// and the query tables that read it.
void FormulaEngine::forceReadersOf(core::EntityId gridId)
{
    for (const core::ColumnKey& reader : graph_.dependentsOfGrid(gridId)) {
        if (isQueryTableNode(reader)) {
            staleInstances_.push_back(queryTableNodeKey(reader.tableId));
            continue;
        }
        const DependencyGraph::Node* node = graph_.node(reader);
        if (node == nullptr) {
            continue;
        }
        const bool readsArea = std::any_of(node->refs.begin(), node->refs.end(), [gridId](const RefSlot& ref) {
            return ref.tableId == gridId && (ref.kind == RefSlot::Kind::RangeAbs || ref.kind == RefSlot::Kind::ColRange);
        });
        if (readsArea) {
            forceColumn(reader);
        }
    }
    for (const core::EntityId queryTableId : graph_.queryTablesReading(gridId)) {
        staleInstances_.push_back(queryTableNodeKey(queryTableId));
    }
}

void FormulaEngine::afterStructureChanged(core::EntityId tableId, const StructureChange& change)
{
    // Whether the bands moved is nothing the events say: the counts as last
    // seen tell. TableOptionsChanged is also a theme change.
    StructureChange effective = change;
    const auto known = bands_.find(tableId);
    if (const core::Table* table = model_.tableById(tableId); table != nullptr) {
        if (known == bands_.end()) {
            bands_.emplace(tableId, std::pair<int, int>{table->headerRows(), table->footerRows()});
        } else {
            effective.bandsChanged = effective.bandsChanged || known->second.first != table->headerRows()
                || known->second.second != table->footerRows();
            known->second = {table->headerRows(), table->footerRows()};
        }
    } else {
        bands_.erase(tableId);
        dataRows_.erase(tableId);
    }

    if (const core::Table* table = model_.tableById(tableId); table != nullptr) {
        const int first = table->firstBodyRow();
        const int count = table->bodyRowCount();
        const auto inBody = [first, count](int row) { return row >= first && row < first + count; };

        // Which rows became data rows and which stopped being them. The bands
        // are counts: rows inserted in a header push the old header rows down
        // into the body, rows removed from a header pull the first data rows
        // up into it, and a band that grows takes rows from the body.
        std::unordered_set<core::EntityId> wasData;
        if (const auto it = dataRows_.find(tableId); it != dataRows_.end()) {
            wasData.insert(it->second.begin(), it->second.end());
        }
        std::vector<int> becameData;
        for (int row = first; row < first + count; ++row) {
            if (wasData.erase(table->rowIdAt(row)) == 0) {
                becameData.push_back(row);
            }
        }
        // What is left was a data row: it is gone, or a band row holds it now.
        std::vector<core::EntityId> leftData;
        for (const core::EntityId rowId : wasData) {
            if (table->rowPos(rowId) >= 0) {
                leftData.push_back(rowId);
            }
        }
        // What the rows are now is what the next change is measured against.
        // The columns are all there already: the coordinator registers a
        // table, or a new formula, before its structure changes.
        dataRows_[tableId] = dataRowIds(*table);

        // Where the new rows went: they are contiguous.
        int insertedAt = -1;
        if (!effective.insertedRows.empty()) {
            insertedAt = table->rowCount();
            for (const core::EntityId rowId : effective.insertedRows) {
                insertedAt = std::min(insertedAt, table->rowPos(rowId));
            }
        }
        const int inserted = insertedAt >= 0 ? static_cast<int>(effective.insertedRows.size()) : 0;

        for (const core::ColumnKey& column : graph_.formulaColumns(tableId)) {
            const auto* node = graph_.node(column);
            // The row offsets the formula reads: "余额$1" looks at the neighbour.
            std::set<int> offsets;
            if (node != nullptr) {
                for (const RefSlot& ref : node->refs) {
                    if (ref.kind == RefSlot::Kind::ColRel && ref.rowDelta != 0) {
                        offsets.insert(ref.rowDelta);
                    }
                }
            }
            // Rows that went away or moved: every row may have another
            // neighbour now. New bands are covered by the rows that became
            // data rows.
            if (!offsets.empty() && (effective.rowsRemoved || effective.rowsReordered || effective.bandsChanged)) {
                forceColumn(column);
                continue;
            }
            const auto addRow = [&](int row) {
                if (inBody(row)) {
                    staleInstances_.push_back(core::CellKey{tableId, table->rowIdAt(row), column.colId});
                }
            };
            // The new rows are computed like every data row.
            for (int row = insertedAt; row < insertedAt + inserted; ++row) {
                addRow(row);
            }
            // A row of a band that is a data row now is computed like one.
            for (const int row : becameData) {
                addRow(row);
            }
            // An old row *offset* rows away from the block reads a new neighbour.
            for (const int offset : offsets) {
                for (int row = insertedAt - offset - (inserted - 1); row <= insertedAt - offset + inserted; ++row) {
                    addRow(row);
                }
            }
        }

        // A row that stopped being a data row is an ordinary cell again: what
        // a formula computed in it is not a value the user typed. It is
        // emptied and reported, so that whatever read it computes again.
        std::vector<core::CellKey> emptied;
        core::Table* live = model_.tableById(tableId);
        for (const core::EntityId rowId : leftData) {
            for (const core::ColumnKey& column : graph_.formulaColumns(tableId)) {
                core::Cell* cell = live->cell(rowId, column.colId);
                if (cell == nullptr || cell->value.isEmpty()) {
                    continue;
                }
                cell->value = core::CellValue{};
                if (cell->isBlank()) {
                    live->eraseCell(rowId, column.colId);
                }
                emptied.push_back(core::CellKey{tableId, rowId, column.colId});
            }
        }
        if (!emptied.empty()) {
            model_.noteCells(tableId, emptied);
            clearedCells_.insert(clearedCells_.end(), emptied.begin(), emptied.end());
        }
    }

    // Only a change of shape reaches further readers: references that broke
    // or healed with it, areas of the table, and the queries that read it.
    // (An options change that left the bands alone reaches no one.)
    const bool shaped = effective.columnsChanged || effective.bandsChanged || effective.rowsRemoved
        || effective.rowsReordered || !effective.insertedRows.empty();
    if (shaped) {
        trackDangling(true);
        forceReadersOf(tableId);
    }
}

void FormulaEngine::rememberDataRows(const core::Table& table)
{
    if (graph_.formulaColumns(table.id()).empty()) {
        dataRows_.erase(table.id());
        return;
    }
    // The rows as they were when the table was last looked at are what the
    // next change is measured against: a column that is only registered does
    // not count as a change.
    dataRows_.try_emplace(table.id(), dataRowIds(table));
}

void FormulaEngine::afterGridRemoved(core::EntityId gridId)
{
    dataRows_.erase(gridId);
    // Everything that read the grid is recomputed without it (#REF!); the
    // grid's own formulas simply drop out of the graph.
    forceReadersOf(gridId);
    graph_.removeGrid(gridId);
    querySources_.erase(gridId);
    trackDangling(true);
}

void FormulaEngine::afterGridAdded(core::EntityId gridId)
{
    // A grid that comes back (undo) heals the references to it.
    forceReadersOf(gridId);
    trackDangling(true);
}

void FormulaEngine::afterCustomFunctionChanged(std::string_view name)
{
    for (const core::ColumnKey& column : graph_.dependentsOfCustomFunction(name)) {
        forceColumn(column);
    }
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

std::vector<core::ColumnKey> FormulaEngine::dependentsOfCustomFunction(std::string_view name) const
{
    return graph_.dependentsOfCustomFunction(name);
}

// ---------------------------------------------------------------------------------------------
// Recalculation
// ---------------------------------------------------------------------------------------------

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

core::CellValue FormulaEngine::syntaxErrorOf(const core::Table& table, int colPos, const std::string& source) const
{
    // The stored IR is empty for a source that does not compile; the reason
    // is compiled again here, once per column and run.
    const CompileResult compiled = compile(Location{table.id(), table.firstBodyRow(), colPos}, source);
    return core::CellValue::error(core::ErrorCode::Syntax, compiled.ok ? std::string("公式无法解析") : compiled.error);
}

bool FormulaEngine::evaluateInstance(const core::CellKey& instance, const Location& where, const FormulaIr* ir,
    const core::CellValue& syntaxError, bool asCycle, RecalcReport& report)
{
    syncSettings();
    core::Table* table = model_.tableById(instance.tableId);
    if (table == nullptr) {
        return false;
    }
    const int rowPos = table->rowPos(instance.rowId);
    if (rowPos < 0 || !table->isBodyRow(rowPos)) {
        return false; // the row is gone, or no longer a data row
    }
    core::CellValue next;
    if (asCycle) {
        next = core::CellValue::error(core::ErrorCode::Cycle, "循环引用");
    } else if (ir != nullptr) {
        next = runtime_->evaluate(*ir, where).value;
    } else {
        next = syntaxError;
    }
    if (next == table->valueAt(rowPos, where.colPos)) {
        return false;
    }
    // The previous result stays until here, so that a formula edited without
    // changing its value does not wake its dependents.
    core::Cell& cell = model_.cellAt(instance.tableId, instance.rowId, instance.colId);
    cell.value = std::move(next);
    if (cell.isBlank()) {
        table->eraseCell(instance.rowId, instance.colId); // the change is reported already
    }
    report.changedCells.push_back(instance);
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
    for (const core::ColumnKey& reader : graph_.dependentsOfGrid(queryTableId)) {
        if (isQueryTableNode(reader)) {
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

RecalcReport FormulaEngine::run(const std::vector<core::CellKey>& edited, const std::function<bool()>& cancel)
{
    RecalcReport report;
    const auto start = std::chrono::steady_clock::now();

    // 1. The seeds: what was edited, and what a change since the last run
    //    made stale — new rows, a changed formula, a renamed reference.
    std::vector<core::CellKey> seeds = std::move(staleInstances_);
    staleInstances_.clear();
    for (const core::ColumnKey& column : staleColumns_) {
        appendInstances(model_, graph_, column, seeds);
    }
    staleColumns_.clear();
    seeds.insert(seeds.end(), edited.begin(), edited.end());
    // The data rows a cleared formula held, and the band rows a formula
    // computed when they were data rows: emptied since the last run.
    report.changedCells.insert(report.changedCells.end(), clearedCells_.begin(), clearedCells_.end());
    const CellSet emptied(clearedCells_.begin(), clearedCells_.end());
    // Data rows of a formula column that something else wrote since the last
    // run: undo putting back what the formula computed.
    const CellSet written(edited.begin(), edited.end());
    seeds.insert(seeds.end(), std::make_move_iterator(clearedCells_.begin()), std::make_move_iterator(clearedCells_.end()));
    clearedCells_.clear();

    const auto isNode = [this](const core::CellKey& key) {
        if (isQueryNode(key)) {
            return model_.queryTableById(key.tableId) != nullptr;
        }
        return graph_.hasFormula(core::ColumnKey{key.tableId, key.colId});
    };

    // 2. The dirty closure (doc 04 section 5.2): the seeds plus every
    //    instance that reads them, directly or through other formulas. A
    //    column whose rows were all added is not added again.
    CellSet dirty;
    std::vector<core::CellKey> order;
    ColumnSet wholeColumns;
    dirty.reserve(seeds.size());
    order.reserve(seeds.size());
    for (const core::CellKey& key : seeds) {
        if (dirty.insert(key).second) {
            order.push_back(key);
        }
    }
    std::vector<core::CellKey> consumers;
    std::vector<core::ColumnKey> readerColumns;
    const auto addColumn = [&](const core::ColumnKey& column) {
        if (wholeColumns.insert(column).second) {
            appendInstances(model_, graph_, column, consumers);
        }
    };
    for (std::size_t i = 0; i < order.size(); ++i) {
        const core::CellKey node = order[i];
        const core::Grid* grid = model_.gridById(node.tableId);
        if (grid == nullptr) {
            continue;
        }
        consumers.clear();
        if (isQueryNode(node)) {
            // A query table is one node: everything that reads it depends on it.
            for (const core::ColumnKey& reader : graph_.dependentsOfGrid(node.tableId)) {
                addColumn(reader);
            }
        } else {
            const int rowPos = grid->rowPos(node.rowId);
            const int colPos = grid->colPos(node.colId);
            if (rowPos < 0 || colPos < 0) {
                continue;
            }
            // Through a relative reference the change reaches one row of the
            // reader; by name or through an area it reaches the whole column.
            graph_.rowDependents(*grid, rowPos, colPos, consumers);
            readerColumns.clear();
            graph_.columnDependents(*grid, rowPos, colPos, readerColumns);
            for (const core::ColumnKey& reader : readerColumns) {
                addColumn(reader);
            }
        }
        for (const core::CellKey& consumer : consumers) {
            if (dirty.insert(consumer).second) {
                order.push_back(consumer);
            }
        }
    }

    // 3. What the dirty formulas compute with, grouped by column: a column
    //    has one formula, whatever number of rows.
    struct FormulaInfo {
        std::optional<FormulaIr> ir; // nullopt: the source does not compile
        core::CellValue syntaxError;
    };
    ColumnMap<std::vector<core::CellKey>> byColumn;
    ColumnMap<FormulaInfo> formulas;
    // The edited data cells, per table: they feed the areas and queries that
    // read them like any dirty instance does.
    std::unordered_map<core::EntityId, std::vector<core::CellKey>> dataByTable;
    for (const core::CellKey& node : order) {
        if (isNode(node)) {
            byColumn[core::ColumnKey{node.tableId, node.colId}].push_back(node);
        } else {
            dataByTable[node.tableId].push_back(node);
        }
    }
    std::unordered_map<core::EntityId, std::vector<core::ColumnKey>> formulaColumnsByTable;
    for (const auto& [column, instances] : byColumn) {
        if (isQueryTableNode(column)) {
            continue;
        }
        formulaColumnsByTable[column.tableId].push_back(column);
        const core::Table* table = model_.tableById(column.tableId);
        const core::Table::Column* stored = table != nullptr ? table->column(column.colId) : nullptr;
        FormulaInfo& info = formulas[column];
        if (stored == nullptr) {
            continue;
        }
        info.ir = FormulaIr::parse(stored->formulaIr);
        if (!info.ir.has_value()) {
            info.syntaxError = syntaxErrorOf(*table, table->colPos(column.colId), stored->formulaSource);
        }
    }

    // 4. The edges inside the dirty set give each node its indegree. A
    //    reference to one cell is an edge from that instance. An area is
    //    shared by every row of the reading column: it is one "group" that
    //    completes once all its dirty instances are done, however many rows
    //    read it — so 50,000 rows reading a column of 50,000 rows do not make
    //    2,500 million edges.
    struct AreaGroup {
        core::ColumnKey consumer;
        std::optional<ReferenceBounds> bounds;
        // A query's source instead of an area: every dirty node of its grid,
        // or of the one column of it that *column* names.
        bool wholeGrid = false;
        core::EntityId column = core::kInvalidId;
        int remaining = 0;   // dirty instances still to do
        bool changed = false; // one of them changed its value
        bool poisoned = false; // an SQL cycle reached one of them
    };
    std::vector<AreaGroup> groups;
    std::unordered_map<core::EntityId, std::vector<std::size_t>> groupsByTable;
    CellMap<int> indegree;
    CellMap<std::vector<core::CellKey>> dependents;

    const auto covers = [&](const AreaGroup& group, const core::CellKey& node) {
        if (isQueryNode(node)) {
            return true; // the query table the area belongs to
        }
        if (!group.bounds.has_value()) {
            // The source of a query: the whole grid, or one column of it.
            return group.wholeGrid || node.colId == group.column;
        }
        const core::Grid* grid = model_.gridById(node.tableId);
        const int row = grid->rowPos(node.rowId);
        const int col = grid->colPos(node.colId);
        return row >= group.bounds->row1 && row <= group.bounds->row2 && col >= group.bounds->col1
            && col <= group.bounds->col2;
    };
    // Whether the dirty node at (rowPos, colId) of *grid* lies in the area.
    const auto inArea = [&](const core::Grid& grid, const ReferenceBounds& bounds, const RefSlot& ref, core::EntityId colId,
                            int rowPos) {
        const int col = grid.colPos(colId);
        if (col < bounds.col1 || col > bounds.col2) {
            return false;
        }
        return ref.kind == RefSlot::Kind::ColRange || (rowPos >= bounds.row1 && rowPos <= bounds.row2);
    };
    const auto addArea = [&](const core::ColumnKey& consumer, const RefSlot& ref) {
        AreaGroup group;
        group.consumer = consumer;
        const core::Grid* grid = model_.gridById(ref.tableId);
        group.bounds = grid != nullptr ? FormulaCompiler::resolveReference(*grid, ref, grid->firstBodyRow()) : std::nullopt;
        if (grid != nullptr && grid->isQueryTable()) {
            // The cells of a query table are results: they change when the query runs.
            group.remaining = static_cast<int>(dirty.count(queryTableNodeKey(ref.tableId)));
        } else if (group.bounds.has_value()) {
            for (const core::ColumnKey& read : formulaColumnsByTable[ref.tableId]) {
                for (const core::CellKey& instance : byColumn[read]) {
                    group.remaining += inArea(*grid, *group.bounds, ref, read.colId, grid->rowPos(instance.rowId)) ? 1 : 0;
                }
            }
            for (const core::CellKey& data : dataByTable[ref.tableId]) {
                group.remaining += inArea(*grid, *group.bounds, ref, data.colId, grid->rowPos(data.rowId)) ? 1 : 0;
            }
        }
        groupsByTable[ref.tableId].push_back(groups.size());
        groups.push_back(std::move(group));
    };

    for (const auto& [column, instances] : byColumn) {
        const core::Table* table = model_.tableById(column.tableId);

        if (isQueryTableNode(column)) {
            // The query waits for the dirty instances of every column it reads.
            const core::CellKey node = queryTableNodeKey(column.tableId);
            for (const GridColumnRef& source : graph_.node(column)->sources) {
                // Every column, or one: the dirty nodes of it hold the query back.
                const core::Grid* grid = model_.gridById(source.gridId);
                const int sourceCol = grid != nullptr && source.colId != core::kInvalidId ? grid->colPos(source.colId) : -1;
                const auto readsSource = [&](core::EntityId colId) {
                    return source.colId == core::kInvalidId || (grid != nullptr && grid->colPos(colId) == sourceCol);
                };
                int remaining = 0;
                for (const core::ColumnKey& read : formulaColumnsByTable[source.gridId]) {
                    remaining += readsSource(read.colId) ? static_cast<int>(byColumn[read].size()) : 0;
                }
                for (const core::CellKey& data : dataByTable[source.gridId]) {
                    remaining += readsSource(data.colId) ? 1 : 0;
                }
                if (remaining == 0) {
                    continue;
                }
                AreaGroup group;
                group.consumer = column;
                group.remaining = remaining;
                group.wholeGrid = source.colId == core::kInvalidId;
                group.column = source.colId;
                groupsByTable[source.gridId].push_back(groups.size());
                groups.push_back(std::move(group));
                ++indegree[node];
            }
            continue;
        }

        const auto info = formulas.find(column);
        if (info == formulas.end() || !info->second.ir.has_value() || table == nullptr) {
            continue;
        }
        const FormulaIr& ir = *info->second.ir;
        std::vector<std::size_t> areaOf(ir.refs.size(), kNoGroup);
        for (const core::CellKey& instance : instances) {
            const int rowPos = table->rowPos(instance.rowId);
            for (std::size_t s = 0; s < ir.refs.size(); ++s) {
                const RefSlot& ref = ir.refs[s];
                const core::Grid* grid = model_.gridById(ref.tableId);

                if (ref.kind == RefSlot::Kind::RangeAbs || ref.kind == RefSlot::Kind::ColRange) {
                    if (areaOf[s] == kNoGroup) {
                        areaOf[s] = groups.size();
                        addArea(column, ref);
                    }
                    // Nothing dirty lies in the area: it holds nobody back.
                    if (groups[areaOf[s]].remaining > 0) {
                        ++indegree[instance];
                    }
                    continue;
                }

                if (grid != nullptr && grid->isQueryTable()) {
                    // A cell named in a query table is a result as well.
                    const core::CellKey source = queryTableNodeKey(ref.tableId);
                    if (dirty.count(source) != 0) {
                        ++indegree[instance];
                        dependents[source].push_back(instance);
                    }
                    continue;
                }
                core::CellKey source;
                if (ref.kind == RefSlot::Kind::ColRel) {
                    // So many data rows up or down from this one.
                    if (!table->isBodyRow(rowPos)) {
                        continue;
                    }
                    const int target = rowPos + ref.rowDelta;
                    if (!table->isBodyRow(target)) {
                        continue; // past the edge: the formula reads null
                    }
                    source = core::CellKey{table->id(), table->rowIdAt(target), ref.colId};
                } else {
                    source = core::CellKey{ref.tableId, ref.rowId, ref.colId};
                }
                // The source may be a formula instance or an edited data cell.
                if (dirty.count(source) != 0) {
                    ++indegree[instance];
                    dependents[source].push_back(instance);
                }
            }
        }
    }

    // 5. Kahn's algorithm: a node runs once all of its dirty inputs are done.
    std::vector<core::CellKey> ready;
    for (const core::CellKey& node : order) {
        if (indegree[node] == 0) {
            ready.push_back(node);
        }
    }
    const CellSet seedSet(seeds.begin(), seeds.end());
    CellMap<int> changedInputs;
    CellSet done;
    // Nodes downstream of a query caught in an SQL cycle: they are left for
    // step 6, like the nodes Kahn's algorithm could not order.
    CellSet poisoned;
    while (!ready.empty()) {
        const core::CellKey node = ready.back();
        ready.pop_back();
        if (cancel && cancel()) {
            report.cancelled = true;
            break;
        }

        const bool query = isQueryNode(node) && model_.queryTableById(node.tableId) != nullptr;
        const core::ColumnKey column{node.tableId, node.colId};
        // Downstream of a query caught in an SQL cycle: such a node can never
        // settle, whatever order the loop finds for it.
        const bool inCycle = poisoned.count(node) != 0;
        bool changed = true;
        bool opensCycle = false;
        if (query) {
            done.insert(node);
            changed = false;
            if (inCycle) {
                changed = markSqlCycle(node.tableId, report);
                if (changed) {
                    report.cycles.push_back(node);
                }
            }
            // A query only runs again when something it read changed, when it
            // is stale, or when it was asked for.
            else if (changedInputs[node] > 0 || seedSet.count(node) != 0) {
                const QueryRefresh refresh = refreshQueryTable(node.tableId, false, report);
                if (refresh != QueryRefresh::NotRun) {
                    ++report.refreshed;
                }
                changed = refresh == QueryRefresh::Changed;
                opensCycle = refresh == QueryRefresh::Cycle;
            }
        } else if (graph_.hasFormula(column)) {
            done.insert(node);
            const auto info = formulas.find(column);
            const core::Table* table = model_.tableById(node.tableId);
            const int rowPos = table != nullptr ? table->rowPos(node.rowId) : -1;
            // Value-equality cutoff (doc 04 section 5.2): a row is only
            // recomputed when one of its dirty inputs actually changed, when
            // it is stale itself, or when the formula is volatile.
            bool needed = changedInputs[node] > 0 || seedSet.count(node) != 0;
            if (!needed && info != formulas.end() && info->second.ir.has_value()) {
                needed = info->second.ir->usesVolatile;
            }
            changed = false;
            if (inCycle && rowPos >= 0) {
                // #CYCLE! is what the instance must show, compiled or not.
                const bool compiled = info != formulas.end() && info->second.ir.has_value();
                changed = evaluateInstance(node, Location{node.tableId, rowPos, table->colPos(node.colId)},
                    compiled ? &*info->second.ir : nullptr, core::CellValue{}, true, report);
                report.cycles.push_back(node);
            } else if (needed && rowPos >= 0) {
                const bool compiled = info != formulas.end() && info->second.ir.has_value();
                changed = evaluateInstance(node, Location{node.tableId, rowPos, table->colPos(node.colId)},
                    compiled ? &*info->second.ir : nullptr,
                    compiled ? core::CellValue{} : (info != formulas.end() ? info->second.syntaxError : core::CellValue{}),
                    false, report);
                // The cell was written from outside the run — emptied when
                // its row stopped being a data row, or put back by an undo:
                // that is a change for whoever reads it, whatever the formula
                // makes of it. The readers may have been computed from another
                // value of the cell.
                changed = changed || emptied.count(node) != 0 || written.count(node) != 0;
                ++report.evaluated;
            } else {
                ++report.skipped;
            }
        } else {
            // An edited data cell: it changed by definition. Its readers wait
            // for it through the edges and areas built above.
            done.insert(node);
        }

        if (changed) {
            for (const core::CellKey& consumer : dependents[node]) {
                ++changedInputs[consumer];
            }
        }
        if (changed || inCycle) {
            for (const std::size_t index : groupsByTable[node.tableId]) {
                if (covers(groups[index], node)) {
                    groups[index].changed = groups[index].changed || changed;
                    groups[index].poisoned = groups[index].poisoned || inCycle;
                }
            }
        }
        if (inCycle) {
            for (const core::CellKey& consumer : dependents[node]) {
                poisoned.insert(consumer);
            }
        }
        for (const core::CellKey& consumer : dependents[node]) {
            if (--indegree[consumer] == 0) {
                ready.push_back(consumer);
            }
        }
        for (const std::size_t index : groupsByTable[node.tableId]) {
            AreaGroup& group = groups[index];
            if (!covers(group, node) || --group.remaining > 0) {
                continue;
            }
            // The area is complete: its readers may run.
            for (const core::CellKey& reader : byColumn[group.consumer]) {
                if (group.changed) {
                    ++changedInputs[reader];
                }
                if (group.poisoned) {
                    poisoned.insert(reader);
                }
                if (--indegree[reader] == 0) {
                    ready.push_back(reader);
                }
            }
        }
        if (opensCycle) {
            // The query is part of the loop: whatever reads it hangs from it,
            // through the cells it names and through the areas of it.
            report.cycles.push_back(node);
            for (const core::CellKey& consumer : dependents[node]) {
                poisoned.insert(consumer);
            }
            for (const std::size_t index : groupsByTable[node.tableId]) {
                if (covers(groups[index], node)) {
                    for (const core::CellKey& reader : byColumn[groups[index].consumer]) {
                        poisoned.insert(reader);
                    }
                }
            }
        }
    }

    // 6. Whatever never became ready sits on a reference cycle, or depends
    //    on one. With a cancelled run it is simply left for the next one.
    for (const core::CellKey& node : order) {
        if (done.count(node) != 0) {
            continue;
        }
        if (report.cancelled) {
            report.pending.push_back(node);
            continue;
        }
        if (!isNode(node)) {
            continue;
        }
        report.cycles.push_back(node);
        if (isQueryNode(node)) {
            refreshQueryTable(node.tableId, true, report);
        } else {
            const core::Table* table = model_.tableById(node.tableId);
            const int rowPos = table != nullptr ? table->rowPos(node.rowId) : -1;
            const auto info = formulas.find(core::ColumnKey{node.tableId, node.colId});
            if (rowPos >= 0 && info != formulas.end()) {
                const bool compiled = info->second.ir.has_value();
                evaluateInstance(node, Location{node.tableId, rowPos, table->colPos(node.colId)},
                    compiled ? &*info->second.ir : nullptr, compiled ? core::CellValue{} : info->second.syntaxError,
                    true, report);
            }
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
    std::vector<core::CellKey> seeds;
    for (const core::ColumnKey& column : graph_.formulaColumns()) {
        appendInstances(model_, graph_, column, seeds);
    }
    for (const core::EntityId queryTableId : graph_.queryTables()) {
        seeds.push_back(queryTableNodeKey(queryTableId));
    }
    return run(seeds, cancel);
}

std::optional<core::CellValue> FormulaEngine::evaluateExpression(const std::string& expression, std::string* error)
{
    // A free expression has no column of its own: a bare column name has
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
    // Without a data row (the selection is a band row) the first one serves.
    Location at = where;
    if (const core::Grid* grid = model_.gridById(where.tableId); grid != nullptr && !grid->isBodyRow(at.rowPos)) {
        at.rowPos = grid->firstBodyRow();
    }
    const core::CellValue value = runtime_->evaluate(compiled.ir, at).value;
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
