#include "core/model/QueryTable.h"

#include "core/util/Clock.h"

#include <cmath>
#include <memory>

namespace ousia::core {

namespace {

const CellValue& emptyValue()
{
    static const CellValue kEmpty;
    return kEmpty;
}

// JSON form of a value as stored in cached_result_json.
Json valueToJson(const CellValue& value)
{
    switch (value.type()) {
    case CellValueType::Empty:
    case CellValueType::Error: return Json(nullptr);
    case CellValueType::Boolean: return Json(value.boolean());
    case CellValueType::Number:
    case CellValueType::Duration: {
        const double number = value.number();
        // Integral magnitudes are stored as integers so that round-trips
        // stay exact and the document stays compact.
        if (std::fabs(number) < 9007199254740992.0 && number == std::floor(number)) {
            return Json(static_cast<std::int64_t>(number));
        }
        return Json(number);
    }
    case CellValueType::DateTime: return Json(formatIsoTimestamp(static_cast<std::int64_t>(value.number())));
    case CellValueType::String: return Json(value.text());
    case CellValueType::Json: {
        if (auto parsed = Json::parse(value.text())) {
            return std::move(*parsed);
        }
        return Json(value.text());
    }
    case CellValueType::Computed: return Json(nullptr);
    }
    return Json(nullptr);
}

CellValue valueFromJson(const Json& json)
{
    switch (json.type()) {
    case Json::Type::Null: return CellValue();
    case Json::Type::Boolean: return CellValue::boolean(json.toBool());
    case Json::Type::Integer: return CellValue::number(static_cast<double>(json.toInt()));
    case Json::Type::Real: return CellValue::number(json.toDouble());
    case Json::Type::String: return CellValue::text(json.toString());
    case Json::Type::Array:
    case Json::Type::Object: return CellValue::json(json.dump());
    }
    return CellValue();
}

} // namespace

Json QueryResult::toJson() const
{
    Json json = Json::object();
    json["columns"] = Json::fromStrings(columns);
    Json rowsJson = Json::array();
    for (const auto& row : rows) {
        Json rowJson = Json::array();
        for (const auto& value : row) {
            rowJson.push_back(valueToJson(value));
        }
        rowsJson.push_back(std::move(rowJson));
    }
    json["rows"] = std::move(rowsJson);
    return json;
}

QueryResult QueryResult::fromJson(const Json& json)
{
    QueryResult result;
    result.columns = Json::toStrings(json["columns"]);
    const std::size_t columnCount = result.columns.size();
    for (const auto& rowJson : json["rows"].elements()) {
        std::vector<CellValue> row;
        row.reserve(columnCount);
        for (std::size_t c = 0; c < columnCount; ++c) {
            row.push_back(valueFromJson(rowJson[c]));
        }
        result.rows.push_back(std::move(row));
    }
    return result;
}

QueryTable::QueryTable(EntityId id, EntityId sheetId, std::string name)
    : CanvasObject(ObjectType::QueryTable, id, sheetId, std::move(name))
{
}

void QueryTable::syncBounds()
{
    double width = 0.0;
    for (const auto& column : colWidths) {
        if (!column.hidden) {
            width += column.value;
        }
    }
    const double rows = static_cast<double>(result.rows.size()) + 1.0; // + header row
    setBounds(Rect{x(), y(), width, rows * defaultRowHeight});
}

std::unique_ptr<CanvasObject> QueryTable::clone() const
{
    auto copy = std::make_unique<QueryTable>(id(), sheetId(), name());
    copyCommonTo(*copy);
    copy->queryId = queryId;
    copy->sqlText = sqlText;
    copy->autoRefresh = autoRefresh;
    copy->showTitle = showTitle;
    copy->alternatingRows = alternatingRows;
    copy->themeJson = themeJson;
    copy->columnFormatsJson = columnFormatsJson;
    copy->result = result;
    copy->lastError = lastError;
    copy->lastRunAt = lastRunAt;
    copy->defaultRowHeight = defaultRowHeight;
    copy->defaultColWidth = defaultColWidth;
    copy->colWidths = colWidths;
    copy->formatIds = formatIds;
    copy->headerValues_ = headerValues_;
    return copy;
}

int QueryTable::rowPos(EntityId rowId) const
{
    return rowId >= 1 && rowId <= static_cast<EntityId>(rowCount()) ? static_cast<int>(rowId - 1) : -1;
}

int QueryTable::colPos(EntityId colId) const
{
    return colId >= 1 && colId <= static_cast<EntityId>(colCount()) ? static_cast<int>(colId - 1) : -1;
}

bool QueryTable::isColHidden(int colPos) const
{
    return colPos >= 0 && colPos < static_cast<int>(colWidths.size()) && colWidths[static_cast<std::size_t>(colPos)].hidden;
}

const CellValue& QueryTable::valueAt(int rowPos, int colPos) const
{
    if (rowPos < 0 || rowPos >= rowCount() || colPos < 0 || colPos >= colCount()) {
        return emptyValue();
    }
    if (rowPos == 0) {
        return headerValues_[static_cast<std::size_t>(colPos)];
    }
    return result.rows[static_cast<std::size_t>(rowPos - 1)][static_cast<std::size_t>(colPos)];
}

std::int32_t QueryTable::formatIdAt(int rowPos, int colPos) const
{
    (void)rowPos;
    return colPos >= 0 && colPos < static_cast<int>(formatIds.size()) ? formatIds[static_cast<std::size_t>(colPos)] : 0;
}

EntityId QueryTable::columnByTitle(std::string_view title) const
{
    for (std::size_t c = 0; c < result.columns.size(); ++c) {
        if (result.columns[c] == title) {
            return static_cast<EntityId>(c + 1);
        }
    }
    return kInvalidId;
}

void QueryTable::setResult(QueryResult value)
{
    result = std::move(value);
    headerValues_.clear();
    headerValues_.reserve(result.columns.size());
    for (const auto& column : result.columns) {
        headerValues_.push_back(CellValue::text(column));
    }
}

void QueryTable::refreshColumnCache(const FormatPool& pool)
{
    const Json formats = Json::parse(columnFormatsJson).value_or(Json::object());
    colWidths.assign(result.columns.size(), ColumnWidth{defaultColWidth, false});
    formatIds.assign(result.columns.size(), 0);
    for (std::size_t c = 0; c < result.columns.size(); ++c) {
        const Json& entry = formats[result.columns[c]];
        colWidths[c].value = entry["width"].toDouble(defaultColWidth);
        colWidths[c].hidden = entry["hidden"].toBool(false);
        if (const Json* format = entry.find("format"); format != nullptr && format->isObject()) {
            formatIds[c] = pool.lookup(cellFormatFromJson(*format));
        }
    }
}

const std::string& QueryTable::columnName(int colPos) const
{
    static const std::string kEmpty;
    return colPos >= 0 && colPos < colCount() ? result.columns[static_cast<std::size_t>(colPos)] : kEmpty;
}

double QueryTable::columnWidth(int colPos) const
{
    return colPos >= 0 && colPos < static_cast<int>(colWidths.size()) ? colWidths[static_cast<std::size_t>(colPos)].value : defaultColWidth;
}

void QueryTable::writeColumnSetting(int colPos, std::string_view key, Json value)
{
    if (colPos < 0 || colPos >= colCount()) {
        return;
    }
    Json formats = Json::parse(columnFormatsJson).value_or(Json::object());
    Json& entry = formats[columnName(colPos)];
    if (entry.isNull()) {
        entry = Json::object();
    }
    entry[key] = std::move(value);
    columnFormatsJson = formats.dump();
}

void QueryTable::setColumnWidth(int colPos, double width)
{
    writeColumnSetting(colPos, "width", Json(width));
    if (colPos >= 0 && colPos < static_cast<int>(colWidths.size())) {
        colWidths[static_cast<std::size_t>(colPos)].value = width;
    }
}

void QueryTable::setColumnHidden(int colPos, bool hidden)
{
    writeColumnSetting(colPos, "hidden", Json(hidden));
    if (colPos >= 0 && colPos < static_cast<int>(colWidths.size())) {
        colWidths[static_cast<std::size_t>(colPos)].hidden = hidden;
    }
}

Json QueryTable::columnFormat(int colPos) const
{
    if (colPos < 0 || colPos >= colCount()) {
        return Json();
    }
    const Json formats = Json::parse(columnFormatsJson).value_or(Json::object());
    const Json* format = formats[columnName(colPos)].find("format");
    return format != nullptr ? *format : Json();
}

void QueryTable::setColumnFormat(int colPos, const Json& format)
{
    writeColumnSetting(colPos, "format", format);
}

TableTheme QueryTable::theme() const
{
    return tableThemeFromJson(Json::parse(themeJson).value_or(Json::object()));
}

void QueryTable::setTheme(const TableTheme& value)
{
    themeJson = tableThemeToJson(value).dump();
}

} // namespace ousia::core
