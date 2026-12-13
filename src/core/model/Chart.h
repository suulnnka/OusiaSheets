#pragma once

#include "core/json/Json.h"
#include "core/model/CanvasObject.h"
#include "core/types/EntityId.h"

#include <optional>
#include <string>
#include <vector>

namespace ousia::core {

// Vector chart bound to a cell region (charts table). Rendering lives in the
// UI; the model only stores the type, title, the bound region and the display
// configuration.
class Chart : public CanvasObject {
public:
    // charts.chart_type
    static constexpr std::string_view kColumn = "column";
    static constexpr std::string_view kStackedColumn = "stacked_column";
    static constexpr std::string_view kBar = "bar";
    static constexpr std::string_view kLine = "line";
    static constexpr std::string_view kArea = "area";
    static constexpr std::string_view kPie = "pie";
    static constexpr std::string_view kDonut = "donut";
    static constexpr std::string_view kScatter = "scatter";

    Chart(EntityId id, EntityId sheetId, std::string name);

    std::string chartType = "column";
    std::string title;
    // charts.source_spec_json as ChartSource (see below).
    std::string sourceSpecJson = "{}";
    // charts.config_json: axes, legend, palette, data labels.
    std::string configJson = "{}";

    std::string displayText() const override { return title.empty() ? name() : title; }
    std::unique_ptr<CanvasObject> clone() const override;

    static bool isValidChartType(std::string_view type);
};

// The rectangular cell region a chart reads from. Ids are row/column ids of
// the source grid (positions + 1 when the source is a query table).
struct ChartSource {
    EntityId tableId = kInvalidId;
    EntityId startRowId = kInvalidId;
    EntityId startColId = kInvalidId;
    EntityId endRowId = kInvalidId;
    EntityId endColId = kInvalidId;
    // The region's first row holds the series names.
    bool namesInFirstRow = true;
    // The region's first column holds the category labels.
    bool categoriesInFirstCol = true;

    bool isValid() const;
    Json toJson() const;
    static std::optional<ChartSource> fromJson(const Json& json);
};

struct ChartSeries {
    std::string name;
    // One entry per category; nullopt for empty/non-numeric cells.
    std::vector<std::optional<double>> values;
};

// Values of a chart's source region resolved against the current document.
struct ChartData {
    bool isValid = false;
    std::string sourceName; // table name
    std::vector<std::string> categories;
    std::vector<ChartSeries> series;
};

// Parses chart.sourceSpecJson (nullopt when malformed or empty).
std::optional<ChartSource> chartSource(const Chart& chart);
void setChartSource(Chart& chart, const ChartSource& source);

class DocumentModel;

// Reads the bound region from the document's current cell values. An empty
// result (isValid == false) means the source table or anchors are gone.
ChartData resolveChartData(const DocumentModel& document, const Chart& chart);

} // namespace ousia::core
