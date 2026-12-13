#include "formula/transpiler/FormulaIr.h"

namespace ousia::formula {

namespace {

core::EntityId readId(const core::Json& json, std::string_view key)
{
    return static_cast<core::EntityId>(json[key].toInt());
}

} // namespace

core::CellKey Location::cellKey(const core::DocumentModel& document) const
{
    const core::Grid* grid = document.gridById(tableId);
    return core::CellKey{tableId, grid != nullptr ? grid->rowIdAt(rowPos) : core::kInvalidId,
        grid != nullptr ? grid->colIdAt(colPos) : core::kInvalidId};
}

core::Json RefSlot::toJson() const
{
    core::Json json = core::Json::object();
    json["slot"] = slot;
    switch (kind) {
    case Kind::Cell:
        json["kind"] = "cell";
        break;
    case Kind::Range:
        json["kind"] = "range";
        break;
    case Kind::ColRange:
        json["kind"] = "col_range";
        break;
    case Kind::RowRange:
        json["kind"] = "row_range";
        break;
    case Kind::TitleCell:
        json["kind"] = "title_cell";
        break;
    case Kind::TitleRange:
        json["kind"] = "title_range";
        break;
    }
    json["table_id"] = static_cast<std::int64_t>(tableId);
    json["explicit_table"] = explicitTable;

    // Cell follows the field names of doc 04 section 3.1.
    if (kind == Kind::Cell || kind == Kind::TitleCell) {
        json["row_id"] = static_cast<std::int64_t>(startRowId);
        json["col_id"] = static_cast<std::int64_t>(startColId);
        json["lock_row"] = lockStartRow;
        json["lock_col"] = lockStartCol;
    } else {
        json["start_row_id"] = static_cast<std::int64_t>(startRowId);
        json["start_col_id"] = static_cast<std::int64_t>(startColId);
        json["end_row_id"] = static_cast<std::int64_t>(endRowId);
        json["end_col_id"] = static_cast<std::int64_t>(endColId);
        json["lock_start_row"] = lockStartRow;
        json["lock_start_col"] = lockStartCol;
        json["lock_end_row"] = lockEndRow;
        json["lock_end_col"] = lockEndCol;
    }
    if (kind == Kind::ColRange) {
        json["include_bands"] = includeBands;
    }
    if (kind == Kind::TitleCell || kind == Kind::TitleRange) {
        json["title"] = title;
    }
    return json;
}

std::optional<RefSlot> RefSlot::fromJson(const core::Json& json, int slot)
{
    const std::string kind = json["kind"].toString();
    RefSlot ref;
    ref.slot = slot;
    if (kind == "cell") ref.kind = Kind::Cell;
    else if (kind == "range") ref.kind = Kind::Range;
    else if (kind == "col_range") ref.kind = Kind::ColRange;
    else if (kind == "row_range") ref.kind = Kind::RowRange;
    else if (kind == "title_cell") ref.kind = Kind::TitleCell;
    else if (kind == "title_range") ref.kind = Kind::TitleRange;
    else return std::nullopt;

    ref.tableId = readId(json, "table_id");
    ref.explicitTable = json["explicit_table"].toBool(false);
    ref.title = json["title"].toString();
    ref.includeBands = json["include_bands"].toBool(false);
    if (ref.kind == Kind::Cell || ref.kind == Kind::TitleCell) {
        ref.startRowId = readId(json, "row_id");
        ref.startColId = readId(json, "col_id");
        ref.lockStartRow = json["lock_row"].toBool(false);
        ref.lockStartCol = json["lock_col"].toBool(false);
    } else {
        ref.startRowId = readId(json, "start_row_id");
        ref.startColId = readId(json, "start_col_id");
        ref.endRowId = readId(json, "end_row_id");
        ref.endColId = readId(json, "end_col_id");
        ref.lockStartRow = json["lock_start_row"].toBool(false);
        ref.lockStartCol = json["lock_start_col"].toBool(false);
        ref.lockEndRow = json["lock_end_row"].toBool(false);
        ref.lockEndCol = json["lock_end_col"].toBool(false);
    }
    return ref;
}

core::Json FormulaIr::toJson() const
{
    core::Json json = core::Json::object();
    json["version"] = kVersion;
    json["mode"] = blockMode ? "block" : "expr";
    json["template"] = text;
    core::Json::Array refsJson;
    refsJson.reserve(refs.size());
    for (const auto& ref : refs) {
        refsJson.push_back(ref.toJson());
    }
    json["refs"] = core::Json(std::move(refsJson));
    if (usesVolatile) {
        json["volatile"] = true;
    }
    if (!customFunctions.empty()) {
        json["custom"] = core::Json::fromStrings(customFunctions);
    }
    return json;
}

std::optional<FormulaIr> FormulaIr::fromJson(const core::Json& json)
{
    if (!json.isObject() || json["version"].toInt() > kVersion) {
        return std::nullopt;
    }
    FormulaIr ir;
    ir.blockMode = json["mode"].toString() == "block";
    ir.text = json["template"].toString();
    ir.usesVolatile = json["volatile"].toBool(false);
    ir.customFunctions = core::Json::toStrings(json["custom"]);
    int slot = 0;
    for (const auto& refJson : json["refs"].elements()) {
        auto ref = RefSlot::fromJson(refJson, slot);
        if (!ref.has_value()) {
            return std::nullopt;
        }
        ir.refs.push_back(std::move(*ref));
        ++slot;
    }
    return ir;
}

std::optional<FormulaIr> FormulaIr::parse(std::string_view json)
{
    const auto parsed = core::Json::parse(json);
    return parsed ? fromJson(*parsed) : std::nullopt;
}

} // namespace ousia::formula
