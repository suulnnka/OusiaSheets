#include "app/commands/ObjectCopy.h"

#include "core/model/Chart.h"
#include "core/model/Document.h"
#include "core/model/Sheet.h"
#include "core/model/Table.h"
#include "formula/transpiler/FormulaCompiler.h"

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

// A table is built row by row and column by column rather than cloned: the
// rows' id -> order-key index is private, and the copy's rows are new.
std::unique_ptr<core::Table> copyTable(const core::Table& origin, core::EntityId id, core::EntityId sheetId,
    const std::string& name, CopyIds& ids)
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
        // The formula comes along; its references are translated once the
        // rows are bound too (below). The source text is rendered again once
        // the table is on its sheet, with the copies' names.
        copy.formulaSource = column.formulaSource;
        // The header cell is the column's own, not one of the row cells.
        copy.header = column.header;
    }
    for (const core::Table::Row& row : origin.rows) {
        core::Table::Row& copy = table->appendRow(ids.copyOf(row.id), row.orderKey, row.height);
        copy.hidden = row.hidden;
        copy.filteredOut = row.filteredOut;
        copy.styleId = row.styleId;
        for (const auto& [colId, cell] : row.cells) {
            copy.cells.emplace(ids.mapped(colId), cell);
        }
    }
    // What a formula reads follows the ids bound so far — the copy's own
    // rows and columns included — so that the copy reads the copies.
    for (std::size_t index = 0; index < origin.cols.size(); ++index) {
        const core::Table::Column& column = origin.cols[index];
        if (column.isFormula()) {
            if (auto ir = formula::FormulaIr::parse(column.formulaIr); ir.has_value()) {
                table->cols[index].formulaIr = formula::FormulaCompiler::translated(*ir,
                    [&ids](core::EntityId from) { return ids.mapped(from); }).serialize();
            }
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
        copy.object = copyTable(*origin, id, sheetId, name, ids);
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

} // namespace ousia::app
