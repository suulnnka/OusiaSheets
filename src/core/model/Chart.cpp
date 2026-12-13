#include "core/model/Chart.h"

#include "core/model/Document.h"
#include "core/model/Grid.h"

#include <array>
#include <utility>

namespace ousia::core {

namespace {

constexpr std::array<std::string_view, 8> kChartTypes{
    "bar", "column", "stacked_column", "line", "area", "pie", "donut", "scatter"};

} // namespace

Chart::Chart(EntityId id, EntityId sheetId, std::string name)
    : CanvasObject(ObjectType::Chart, id, sheetId, std::move(name))
{
}

bool Chart::isValidChartType(std::string_view type)
{
    for (const auto candidate : kChartTypes) {
        if (candidate == type) {
            return true;
        }
    }
    return false;
}

std::unique_ptr<CanvasObject> Chart::clone() const
{
    auto copy = std::make_unique<Chart>(id(), sheetId(), name());
    copyCommonTo(*copy);
    copy->chartType = chartType;
    copy->title = title;
    copy->sourceSpecJson = sourceSpecJson;
    copy->configJson = configJson;
    return copy;
}

bool ChartSource::isValid() const
{
    return tableId != kInvalidId && startRowId != kInvalidId && startColId != kInvalidId
        && endRowId != kInvalidId && endColId != kInvalidId;
}

Json ChartSource::toJson() const
{
    Json json = Json::object();
    json["table_id"] = tableId;
    json["start_row_id"] = startRowId;
    json["start_col_id"] = startColId;
    json["end_row_id"] = endRowId;
    json["end_col_id"] = endColId;
    json["names_in_first_row"] = namesInFirstRow;
    json["categories_in_first_col"] = categoriesInFirstCol;
    return json;
}

std::optional<ChartSource> ChartSource::fromJson(const Json& json)
{
    ChartSource source;
    source.tableId = static_cast<EntityId>(json["table_id"].toInt());
    source.startRowId = static_cast<EntityId>(json["start_row_id"].toInt());
    source.startColId = static_cast<EntityId>(json["start_col_id"].toInt());
    source.endRowId = static_cast<EntityId>(json["end_row_id"].toInt());
    source.endColId = static_cast<EntityId>(json["end_col_id"].toInt());
    source.namesInFirstRow = json["names_in_first_row"].toBool(true);
    source.categoriesInFirstCol = json["categories_in_first_col"].toBool(true);
    if (!source.isValid()) {
        return std::nullopt;
    }
    return source;
}

std::optional<ChartSource> chartSource(const Chart& chart)
{
    const auto json = Json::parse(chart.sourceSpecJson);
    return json ? ChartSource::fromJson(*json) : std::nullopt;
}

void setChartSource(Chart& chart, const ChartSource& source)
{
    chart.sourceSpecJson = source.toJson().dump();
}

ChartData resolveChartData(const DocumentModel& document, const Chart& chart)
{
    ChartData data;
    const auto source = chartSource(chart);
    const Grid* grid = source ? document.gridById(source->tableId) : nullptr;
    if (!source || grid == nullptr) {
        return data;
    }
    const int r1 = grid->rowPos(source->startRowId);
    const int r2 = grid->rowPos(source->endRowId);
    const int c1 = grid->colPos(source->startColId);
    const int c2 = grid->colPos(source->endColId);
    if (r1 < 0 || r2 < r1 || c1 < 0 || c2 < c1) {
        return data;
    }

    const int firstDataRow = source->namesInFirstRow ? r1 + 1 : r1;
    const int firstValueCol = source->categoriesInFirstCol ? c1 + 1 : c1;
    data.sourceName = grid->name();
    data.isValid = true;

    if (source->categoriesInFirstCol) {
        for (int r = firstDataRow; r <= r2; ++r) {
            data.categories.push_back(grid->valueAt(r, c1).toPlainString());
        }
    } else {
        data.categories.resize(static_cast<std::size_t>(std::max(0, r2 - firstDataRow + 1)));
    }

    for (int c = firstValueCol; c <= c2; ++c) {
        ChartSeries series;
        series.name = source->namesInFirstRow ? grid->valueAt(r1, c).toPlainString() : std::string();
        for (int r = firstDataRow; r <= r2; ++r) {
            series.values.push_back(grid->valueAt(r, c).numeric());
        }
        data.series.push_back(std::move(series));
    }
    return data;
}

} // namespace ousia::core
