#include "app/commands/ObjectCopy.h"

#include "core/model/Chart.h"
#include "core/model/Document.h"
#include "core/model/Sheet.h"
#include "core/model/Table.h"
#include "formula/FormulaEngine.h"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ousia::app {
namespace {

// Sort, filter and conditional rules name rows, columns and tables by id
// under these keys (the rule editors of the inspector write them).
bool isIdKey(std::string_view key)
{
    return key == "tableId" || key == "rowId" || key == "colId" || key == "startRowId" || key == "startColId"
        || key == "endRowId" || key == "endColId";
}

bool isIdListKey(std::string_view key)
{
    return key == "rows" || key == "cols";
}

core::Json mappedId(const core::Json& value, const CopyIds& ids)
{
    return core::Json(ids.mapped(static_cast<core::EntityId>(value.toInt())));
}

core::Json remapIds(const core::Json& json, const CopyIds& ids)
{
    if (json.isArray()) {
        core::Json out = core::Json::array();
        for (const core::Json& item : json.elements()) {
            out.push_back(remapIds(item, ids));
        }
        return out;
    }
    if (!json.isObject()) {
        return json;
    }
    core::Json out = core::Json::object();
    for (const auto& [key, value] : json.items()) {
        if (isIdKey(key) && value.isInteger()) {
            out.set(key, mappedId(value, ids));
        } else if (isIdListKey(key) && value.isArray()) {
            core::Json list = core::Json::array();
            for (const core::Json& item : value.elements()) {
                list.push_back(item.isInteger() ? mappedId(item, ids) : item);
            }
            out.set(key, std::move(list));
        } else {
            out.set(key, remapIds(value, ids));
        }
    }
    return out;
}

// The rules JSON with the copy's ids; the text itself when it does not parse
// (the model keeps such a text as it is).
std::string remapRules(const std::string& json, const CopyIds& ids)
{
    const std::optional<core::Json> parsed = core::Json::parse(json);
    return parsed.has_value() ? remapIds(*parsed, ids).dump() : json;
}

// Points every reference of the formula at the copies of what it read. Row
// and column ids belong to one grid, so they only follow when the grid does:
// a reference to a table that was not copied stays as it was.
void translate(formula::FormulaIr& ir, const CopyIds& ids)
{
    for (formula::RefSlot& ref : ir.refs) {
        const core::EntityId table = ids.mapped(ref.tableId);
        if (table == ref.tableId) {
            continue;
        }
        ref.tableId = table;
        ref.startRowId = ids.mapped(ref.startRowId);
        ref.startColId = ids.mapped(ref.startColId);
        ref.endRowId = ids.mapped(ref.endRowId);
        ref.endColId = ids.mapped(ref.endColId);
    }
}

// A table is built row by row and column by column rather than cloned: the
// rows' id -> order-key index is private, and the copy's rows are new.
std::unique_ptr<core::Table> copyTable(const core::Table& origin, core::EntityId id, core::EntityId sheetId,
    const std::string& name, CopyIds& ids, std::vector<CopiedFormula>& formulas)
{
    auto table = std::make_unique<core::Table>(id, sheetId, name);
    table->setBounds(origin.bounds());
    table->setRotation(origin.rotation());
    table->setLocked(origin.isLocked());
    table->setVisible(origin.isVisible());
    table->setZIndex(origin.zIndex());
    table->options = origin.options;

    for (const core::Table::Column& column : origin.cols) {
        core::Table::Column& copy = table->appendColumn(ids.copyOf(column.id), column.orderKey, column.width);
        copy.hidden = column.hidden;
        copy.styleId = column.styleId;
    }
    for (const core::Table::Row& row : origin.rows) {
        core::Table::Row& copy = table->appendRow(ids.copyOf(row.id), row.orderKey, row.height);
        copy.hidden = row.hidden;
        copy.filteredOut = row.filteredOut;
        copy.styleId = row.styleId;
        for (const auto& [colId, cell] : row.cells) {
            const core::EntityId col = ids.mapped(colId);
            if (!cell.isFormula()) {
                copy.cells.emplace(col, cell);
                continue;
            }
            // The formula comes back through the engine once the table is on
            // its sheet; what the cell carries besides its content stays.
            core::Cell rest = cell;
            rest.value = core::CellValue{};
            rest.cached = core::CellValue{};
            rest.formula.clear();
            rest.formulaIr.clear();
            if (!rest.isBlank()) {
                copy.cells.emplace(col, std::move(rest));
            }
            CopiedFormula formula;
            formula.key = core::CellKey{table->id(), copy.id, col};
            formula.source = cell.formula;
            if (!cell.formulaIr.empty()) {
                if (auto ir = formula::FormulaIr::parse(cell.formulaIr); ir.has_value()) {
                    translate(*ir, ids);
                    formula.ir = std::move(*ir);
                }
            }
            formulas.push_back(std::move(formula));
        }
    }
    for (const core::MergedRange& range : origin.mergedRanges) {
        table->mergedRanges.push_back(core::MergedRange{ids.fresh(), ids.mapped(range.startRowId),
            ids.mapped(range.startColId), ids.mapped(range.endRowId), ids.mapped(range.endColId)});
    }
    // The rules name the rows and columns by id, so they follow last.
    table->sortRulesJson = remapRules(origin.sortRulesJson, ids);
    table->filterRulesJson = remapRules(origin.filterRulesJson, ids);
    table->conditionalRulesJson = remapRules(origin.conditionalRulesJson, ids);
    return table;
}

} // namespace

ObjectCopy copyObject(const core::DocumentModel& model, const core::CanvasObject& source, core::EntityId sheetId,
    CopyIds& ids)
{
    ObjectCopy copy;
    const core::EntityId id = ids.copyOf(source.id());
    const std::string name = model.uniqueObjectName(sheetId, source.name());

    if (const auto* origin = dynamic_cast<const core::Table*>(&source)) {
        copy.object = copyTable(*origin, id, sheetId, name, ids, copy.formulas);
        return copy;
    }
    copy.object = source.clone();
    copy.object->setId(id);
    copy.object->setSheetId(sheetId);
    copy.object->setName(name);
    if (const auto* origin = dynamic_cast<const core::Chart*>(&source)) {
        const std::optional<core::ChartSource> spec = core::chartSource(*origin);
        auto* chart = dynamic_cast<core::Chart*>(copy.object.get());
        if (spec.has_value() && chart != nullptr) {
            core::ChartSource sourceSpec = *spec;
            const core::EntityId table = ids.mapped(spec->tableId);
            if (table != spec->tableId) {
                sourceSpec.tableId = table;
                sourceSpec.startRowId = ids.mapped(spec->startRowId);
                sourceSpec.startColId = ids.mapped(spec->startColId);
                sourceSpec.endRowId = ids.mapped(spec->endRowId);
                sourceSpec.endColId = ids.mapped(spec->endColId);
            }
            core::setChartSource(*chart, sourceSpec);
        }
    }
    return copy;
}

void storeFormulas(CommandContext& ctx, const std::vector<CopiedFormula>& formulas)
{
    std::vector<core::CellKey> keys;
    for (const CopiedFormula& formula : formulas) {
        const core::Table* table = ctx.model.tableById(formula.key.tableId);
        const int row = table != nullptr ? table->rowPos(formula.key.rowId) : -1;
        const int col = table != nullptr ? table->colPos(formula.key.colId) : -1;
        if (row < 0 || col < 0) {
            continue;
        }
        // The source is written the way it reads in the copy: the names are
        // the copies' and the ids the new ones.
        std::string source = formula.source;
        if (formula.ir.has_value()) {
            source = ctx.formulaEngine.renderSource(formula::Location{formula.key.tableId, row, col}, *formula.ir);
        }
        std::string error;
        (void)ctx.formulaEngine.setFormula(formula.key, source, &error);
        keys.push_back(formula.key);
    }
    // One event per table, like the cell commands.
    std::vector<core::EntityId> tables;
    for (const core::CellKey& key : keys) {
        if (std::find(tables.begin(), tables.end(), key.tableId) == tables.end()) {
            tables.push_back(key.tableId);
        }
    }
    for (const core::EntityId tableId : tables) {
        std::vector<core::CellKey> grouped;
        for (const core::CellKey& key : keys) {
            if (key.tableId == tableId) {
                grouped.push_back(key);
            }
        }
        ctx.model.noteCells(tableId, grouped);
    }
}

} // namespace ousia::app
