#include "formula/transpiler/FormulaIr.h"

namespace ousia::formula {

namespace {

core::EntityId readId(const core::Json& json, std::string_view key)
{
    return static_cast<core::EntityId>(json[key].toInt());
}

void writeId(core::Json& json, const char* key, core::EntityId id)
{
    json[key] = static_cast<std::int64_t>(id);
}

const char* kindName(RefSlot::Kind kind)
{
    switch (kind) {
    case RefSlot::Kind::ColRel: return "col_rel";
    case RefSlot::Kind::CellAbs: return "cell_abs";
    case RefSlot::Kind::RangeAbs: return "range_abs";
    case RefSlot::Kind::ColRange: return "col_range";
    }
    return "cell_abs";
}

} // namespace

core::ColumnKey Location::columnKey(const core::DocumentModel& document) const
{
    const core::Grid* grid = document.gridById(tableId);
    return core::ColumnKey{tableId, grid != nullptr ? grid->colIdAt(colPos) : core::kInvalidId};
}

core::Json RefSlot::toJson() const
{
    core::Json json = core::Json::object();
    json["slot"] = slot;
    json["kind"] = kindName(kind);
    writeId(json, "table_id", tableId);
    if (explicitTable) {
        json["explicit_table"] = true;
    }

    switch (kind) {
    case Kind::ColRel:
        // Field names as in doc 04 section 3.1.
        writeId(json, "col_id", colId);
        json["row_delta"] = rowDelta;
        if (useHeaderName) {
            json["use_header_name"] = true;
        }
        break;
    case Kind::CellAbs:
        writeId(json, "row_id", rowId);
        writeId(json, "col_id", colId);
        break;
    case Kind::RangeAbs:
        writeId(json, "start_row_id", startRowId);
        writeId(json, "start_col_id", startColId);
        writeId(json, "end_row_id", endRowId);
        writeId(json, "end_col_id", endColId);
        break;
    case Kind::ColRange:
        writeId(json, "start_col_id", startColId);
        writeId(json, "end_col_id", endColId);
        if (includeBands) {
            json["include_bands"] = true;
        }
        if (useHeaderName) {
            json["use_header_name"] = true;
        }
        break;
    }
    return json;
}

std::optional<RefSlot> RefSlot::fromJson(const core::Json& json, int slot)
{
    const std::string kind = json["kind"].toString();
    RefSlot ref;
    ref.slot = slot;
    if (kind == "col_rel") ref.kind = Kind::ColRel;
    else if (kind == "cell_abs") ref.kind = Kind::CellAbs;
    else if (kind == "range_abs") ref.kind = Kind::RangeAbs;
    else if (kind == "col_range") ref.kind = Kind::ColRange;
    else return std::nullopt;

    ref.tableId = readId(json, "table_id");
    ref.explicitTable = json["explicit_table"].toBool(false);
    ref.useHeaderName = json["use_header_name"].toBool(false);
    ref.includeBands = json["include_bands"].toBool(false);
    ref.colId = readId(json, "col_id");
    ref.rowId = readId(json, "row_id");
    ref.startRowId = readId(json, "start_row_id");
    ref.startColId = readId(json, "start_col_id");
    ref.endRowId = readId(json, "end_row_id");
    ref.endColId = readId(json, "end_col_id");
    ref.rowDelta = static_cast<std::int32_t>(json["row_delta"].toInt());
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
    if (!json.isObject() || json["version"].toInt() != kVersion) {
        return std::nullopt; // not a column formula IR: nothing can run it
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
