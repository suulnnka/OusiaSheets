#pragma once

#include "core/model/Chart.h"

#include <QRectF>

#include <string_view>

class QPainter;

namespace ousia::ui {

// The vector chart painter (doc 02 section 3.5): column, stacked column, bar,
// line, area, pie, donut and scatter charts, drawn with QPainter so that the
// canvas, the PDF and the SVG exports share one code path.
class ChartRenderer {
public:
    // Paints *data* into *rect* (device coordinates). *chartType* is one of
    // core::Chart's type strings; *configJson* is Chart::configJson with the
    // keys showLegend (bool), showDataLabels (bool), showGrid (bool),
    // legendPosition ("bottom" | "right"), yMin and yMax (numbers, optional),
    // colors (array of "#RRGGBB", optional), smoothLines (bool, line charts).
    // An invalid or empty *data* paints the title and the note "没有可显示的数据".
    static void paint(QPainter* painter, const QRectF& rect, const core::ChartData& data, std::string_view chartType,
        std::string_view configJson);

    // A data point worth labelling: numbers are shown in shortest form,
    // large ones with a k/M suffix.
    static QString axisLabel(double value);

    // Default series colours, cycled by index.
    static QColor seriesColor(int index, std::string_view configJson);
};

} // namespace ousia::ui
