// ChartRenderer.h names QColor without including it; pull it in first.
#include <QColor>

#include "ui/ChartRenderer.h"

#include "core/json/Json.h"
#include "ui/Theme.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QStringList>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace ousia::ui {

namespace {

constexpr double kTopMargin = 8.0;       // breathing room below the card title
constexpr double kLegendSwatch = 10.0;   // colour square edge
constexpr double kLegendGap = 6.0;       // between swatch and name
constexpr double kLegendItemPad = 16.0;  // between legend items
constexpr double kPointRadius = 3.0;     // line-chart point marks
constexpr double kScatterRadius = 4.0;
constexpr double kEpsilon = 1e-9;

QString toQString(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

// Chart::configJson: showLegend, showDataLabels, showGrid, legendPosition,
// yMin, yMax, colors, smoothLines — plus yAxisPrefix / yAxisSuffix around the
// value tick labels.
struct ChartConfig {
    bool showLegend = true;
    bool showDataLabels = false;
    bool showGrid = true;
    bool legendOnRight = false;
    bool smoothLines = false;
    bool hasYMin = false;
    bool hasYMax = false;
    double yMin = 0.0;
    double yMax = 0.0;
    QStringList colors;
    QString yAxisPrefix;
    QString yAxisSuffix;
};

ChartConfig parseConfig(std::string_view configJson)
{
    ChartConfig config;
    const std::optional<core::Json> parsed = core::Json::parse(configJson);
    if (!parsed) {
        return config;
    }
    const core::Json& json = *parsed;
    config.showLegend = json["showLegend"].toBool(true);
    config.showDataLabels = json["showDataLabels"].toBool(false);
    config.showGrid = json["showGrid"].toBool(true);
    config.smoothLines = json["smoothLines"].toBool(false);
    config.legendOnRight = json["legendPosition"].toString("bottom") == "right";
    config.yAxisPrefix = toQString(json["yAxisPrefix"].toString(""));
    config.yAxisSuffix = toQString(json["yAxisSuffix"].toString(""));
    if (const core::Json* value = json.find("yMin"); value != nullptr && value->isNumber()) {
        config.yMin = value->toDouble();
        config.hasYMin = true;
    }
    if (const core::Json* value = json.find("yMax"); value != nullptr && value->isNumber()) {
        config.yMax = value->toDouble();
        config.hasYMax = true;
    }
    if (const core::Json* colors = json.find("colors"); colors != nullptr && colors->isArray()) {
        for (const core::Json& entry : colors->elements()) {
            config.colors.append(toQString(entry.toString()));
        }
    }
    return config;
}

// The smallest "nice" step (1/2/5 × 10^n) whose ticks from ⌊lo⌋ to ⌈hi⌉ stay
// within six labels.
double niceStep(double lo, double hi)
{
    const double range = hi - lo;
    if (!(range > 0.0) || !std::isfinite(range)) {
        return 1.0;
    }
    const double raw = range / 4.0;
    const double magnitude = std::pow(10.0, std::floor(std::log10(raw)));
    for (const double factor : {1.0, 2.0, 5.0, 10.0}) {
        const double step = factor * magnitude;
        const double count = std::ceil(hi / step) - std::floor(lo / step) + 1.0;
        if (count <= 6.0) {
            return step;
        }
    }
    return 10.0 * magnitude;
}

QVector<double> niceTicks(double lo, double hi, double& axisLo, double& axisHi)
{
    const double step = niceStep(lo, hi);
    axisLo = std::floor(lo / step + kEpsilon) * step;
    axisHi = std::ceil(hi / step - kEpsilon) * step;
    if (!(axisHi > axisLo)) {
        axisHi = axisLo + step;
    }
    QVector<double> ticks;
    const int count = static_cast<int>(std::lround((axisHi - axisLo) / step));
    for (int i = 0; i <= count; ++i) {
        ticks.append(axisLo + step * static_cast<double>(i));
    }
    return ticks;
}

double seriesValueAt(const core::ChartSeries& series, int index)
{
    if (index < 0 || index >= static_cast<int>(series.values.size())) {
        return 0.0;
    }
    const std::optional<double>& value = series.values[static_cast<std::size_t>(index)];
    return value.value_or(0.0);
}

// The number of plotted slots: the longest series, at least the category count.
int slotCountFor(const core::ChartData& data)
{
    int count = static_cast<int>(data.categories.size());
    for (const core::ChartSeries& series : data.series) {
        count = std::max(count, static_cast<int>(series.values.size()));
    }
    return count;
}

// The note shown for invalid or empty data.
void drawNote(QPainter* painter, const QRectF& rect)
{
    const Theme& t = theme();
    painter->save();
    painter->setFont(t.sans(t.baseFontSize));
    painter->setPen(QPen(t.chromeText));
    painter->drawText(rect, Qt::AlignCenter, QString::fromUtf8("没有可显示的数据"));
    painter->restore();
}

// A bar with one rounded end (0 top, 1 right, 2 bottom, 3 left) or no
// rounding (4).
QPainterPath roundedEndBar(const QRectF& bar, double radius, int end)
{
    QPainterPath path;
    if (bar.width() <= 0.0 || bar.height() <= 0.0) {
        return path;
    }
    if (end >= 4) {
        path.addRect(bar);
        return path;
    }
    const double r = std::max(0.0, std::min({radius, bar.width() / 2.0, bar.height() / 2.0}));
    if (r <= 0.0) {
        path.addRect(bar);
        return path;
    }
    switch (end) {
    case 0: // top
        path.moveTo(bar.left(), bar.bottom());
        path.lineTo(bar.left(), bar.top() + r);
        path.quadTo(bar.left(), bar.top(), bar.left() + r, bar.top());
        path.lineTo(bar.right() - r, bar.top());
        path.quadTo(bar.right(), bar.top(), bar.right(), bar.top() + r);
        path.lineTo(bar.right(), bar.bottom());
        break;
    case 1: // right
        path.moveTo(bar.left(), bar.top());
        path.lineTo(bar.right() - r, bar.top());
        path.quadTo(bar.right(), bar.top(), bar.right(), bar.top() + r);
        path.lineTo(bar.right(), bar.bottom() - r);
        path.quadTo(bar.right(), bar.bottom(), bar.right() - r, bar.bottom());
        path.lineTo(bar.left(), bar.bottom());
        break;
    case 2: // bottom
        path.moveTo(bar.left(), bar.top());
        path.lineTo(bar.right(), bar.top());
        path.lineTo(bar.right(), bar.bottom() - r);
        path.quadTo(bar.right(), bar.bottom(), bar.right() - r, bar.bottom());
        path.lineTo(bar.left() + r, bar.bottom());
        path.quadTo(bar.left(), bar.bottom(), bar.left(), bar.bottom() - r);
        path.lineTo(bar.left(), bar.top());
        break;
    default: // left
        path.moveTo(bar.right(), bar.top());
        path.lineTo(bar.left() + r, bar.top());
        path.quadTo(bar.left(), bar.top(), bar.left(), bar.top() + r);
        path.lineTo(bar.left(), bar.bottom() - r);
        path.quadTo(bar.left(), bar.bottom(), bar.left() + r, bar.bottom());
        path.lineTo(bar.right(), bar.bottom());
        break;
    }
    path.closeSubpath();
    return path;
}

// A polyline through *points*, optionally smoothed with Catmull-Rom splines
// turned into cubic Bézier segments.
QPainterPath polylinePath(const QVector<QPointF>& points, bool smooth)
{
    QPainterPath path;
    if (points.isEmpty()) {
        return path;
    }
    path.moveTo(points.first());
    if (!smooth || points.size() < 2) {
        for (int i = 1; i < points.size(); ++i) {
            path.lineTo(points.at(i));
        }
        return path;
    }
    const int last = points.size() - 1;
    for (int i = 0; i < last; ++i) {
        const QPointF& p0 = points.at(std::max(i - 1, 0));
        const QPointF& p1 = points.at(i);
        const QPointF& p2 = points.at(i + 1);
        const QPointF& p3 = points.at(std::min(i + 2, last));
        const QPointF c1(p1.x() + (p2.x() - p0.x()) / 6.0, p1.y() + (p2.y() - p0.y()) / 6.0);
        const QPointF c2(p2.x() - (p3.x() - p1.x()) / 6.0, p2.y() - (p3.y() - p1.y()) / 6.0);
        path.cubicTo(c1, c2, p2);
    }
    return path;
}

// One plotted point of a line / area series, keeping its value for labels.
struct ChartPoint {
    QPointF pos;
    double value = 0.0;
};

// Runs of consecutive present points; a null value breaks the line.
void appendRuns(const core::ChartSeries& series, int count, const std::function<QPointF(int)>& pointAt,
    QVector<QVector<ChartPoint>>& runs)
{
    QVector<ChartPoint> run;
    for (int i = 0; i < count; ++i) {
        const bool present = i < static_cast<int>(series.values.size())
            && series.values[static_cast<std::size_t>(i)].has_value();
        if (present) {
            run.append(ChartPoint{pointAt(i), seriesValueAt(series, i)});
        } else if (!run.isEmpty()) {
            runs.append(run);
            run.clear();
        }
    }
    if (!run.isEmpty()) {
        runs.append(run);
    }
}

void drawLegend(QPainter* painter, const QVector<QPair<QColor, QString>>& items, const QRectF& content,
    double legendBottomH, double legendRightW, const QFontMetricsF& metrics)
{
    if (items.isEmpty()) {
        return;
    }
    const Theme& t = theme();
    painter->save();
    painter->setFont(t.sans(t.chromeFontSize));
    painter->setRenderHint(QPainter::Antialiasing, true);
    if (legendRightW > 0.0) {
        const double x = content.right() - legendRightW;
        double y = content.top() + 2.0;
        for (const auto& item : items) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(item.first);
            painter->drawRoundedRect(
                QRectF(x, y + (metrics.height() - kLegendSwatch) / 2.0, kLegendSwatch, kLegendSwatch), 2.0, 2.0);
            painter->setPen(QPen(t.chromeText));
            painter->drawText(QRectF(x + kLegendSwatch + kLegendGap, y, legendRightW - kLegendSwatch - kLegendGap,
                                  metrics.height()),
                Qt::AlignLeft | Qt::AlignVCenter, item.second);
            y += metrics.height() + 6.0;
        }
    } else {
        const double stripTop = content.bottom() - legendBottomH;
        double total = kLegendItemPad * static_cast<double>(std::max<int>(items.size() - 1, 0));
        QVector<double> widths;
        widths.reserve(items.size());
        for (const auto& item : items) {
            const double w = kLegendSwatch + kLegendGap + metrics.horizontalAdvance(item.second);
            widths.append(w);
            total += w;
        }
        double x = content.center().x() - total / 2.0;
        for (int i = 0; i < items.size(); ++i) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(items.at(i).first);
            painter->drawRoundedRect(
                QRectF(x, stripTop + (legendBottomH - kLegendSwatch) / 2.0, kLegendSwatch, kLegendSwatch), 2.0, 2.0);
            painter->setPen(QPen(t.chromeText));
            painter->drawText(QRectF(x + kLegendSwatch + kLegendGap, stripTop,
                                  widths.at(i) - kLegendSwatch - kLegendGap, legendBottomH),
                Qt::AlignLeft | Qt::AlignVCenter, items.at(i).second);
            x += widths.at(i) + kLegendItemPad;
        }
    }
    painter->restore();
}

QString tickLabel(double value, const ChartConfig& config)
{
    return config.yAxisPrefix + ChartRenderer::axisLabel(value) + config.yAxisSuffix;
}

} // namespace

QString ChartRenderer::axisLabel(double value)
{
    if (!std::isfinite(value)) {
        return QStringLiteral("0");
    }
    const double magnitude = std::abs(value);
    if (magnitude >= 1e6) {
        return QString::number(value / 1e6, 'g', 4) + QStringLiteral("M");
    }
    if (magnitude >= 1e3) {
        return QString::number(value / 1e3, 'g', 4) + QStringLiteral("k");
    }
    return QString::number(value, 'g', 12);
}

QColor ChartRenderer::seriesColor(int index, std::string_view configJson)
{
    const ChartConfig config = parseConfig(configJson);
    if (index >= 0 && index < config.colors.size()) {
        const QColor color(config.colors.at(index));
        if (color.isValid()) {
            return color;
        }
    }
    const QVector<QColor>& palette = Theme::chartPalette();
    if (palette.isEmpty()) {
        return QColor(128, 128, 128);
    }
    int slot = index % palette.size();
    if (slot < 0) {
        slot += palette.size();
    }
    return palette.at(slot);
}

void ChartRenderer::paint(QPainter* painter, const QRectF& rect, const core::ChartData& data,
    std::string_view chartType, std::string_view configJson)
{
    if (painter == nullptr) {
        return;
    }
    const ChartConfig config = parseConfig(configJson);
    const Theme& t = theme();

    std::string_view type = chartType;
    const bool knownType = type == core::Chart::kColumn || type == core::Chart::kStackedColumn
        || type == core::Chart::kBar || type == core::Chart::kLine || type == core::Chart::kArea
        || type == core::Chart::kPie || type == core::Chart::kDonut || type == core::Chart::kScatter;
    if (!knownType) {
        type = core::Chart::kColumn;
    }
    const bool isPie = type == core::Chart::kPie || type == core::Chart::kDonut;
    const bool isDonut = type == core::Chart::kDonut;
    const bool isScatter = type == core::Chart::kScatter;
    const bool isHorizontalBar = type == core::Chart::kBar;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    // Empty or broken data: no series, or no finite value anywhere.
    const bool hasPlottableValue = std::any_of(data.series.cbegin(), data.series.cend(),
        [](const core::ChartSeries& series) {
            for (const std::optional<double>& value : series.values) {
                if (value && std::isfinite(*value)) {
                    return true;
                }
            }
            return false;
        });
    if (!data.isValid || data.series.empty() || !hasPlottableValue) {
        drawNote(painter, rect);
        painter->restore();
        return;
    }

    const QFont labelFont = t.sans(t.chromeFontSize);
    const QFontMetricsF metrics(labelFont);
    const double fh = metrics.height();

    QRectF content = rect.adjusted(0.0, kTopMargin, 0.0, 0.0);
    if (content.width() < 24.0 || content.height() < 24.0) {
        painter->restore();
        return;
    }

    const int seriesCount = static_cast<int>(data.series.size());
    QVector<QColor> seriesColors;
    seriesColors.reserve(seriesCount);
    for (int s = 0; s < seriesCount; ++s) {
        seriesColors.append(seriesColor(s, configJson));
    }

    // ---- legend items: series names, or the slice categories of a pie --------
    QVector<QPair<QColor, QString>> legendItems;
    if (isPie) {
        const core::ChartSeries& slices = data.series.front();
        for (int i = 0; i < static_cast<int>(slices.values.size()); ++i) {
            const std::optional<double>& value = slices.values[static_cast<std::size_t>(i)];
            if (value && *value > 0.0) {
                const QString name = i < static_cast<int>(data.categories.size())
                    ? toQString(data.categories[static_cast<std::size_t>(i)])
                    : QString();
                legendItems.append(qMakePair(seriesColor(i, configJson), name));
            }
        }
    } else {
        for (int s = 0; s < seriesCount; ++s) {
            const QString name = toQString(data.series[static_cast<std::size_t>(s)].name);
            if (!name.isEmpty()) {
                legendItems.append(qMakePair(seriesColors.at(s), name));
            }
        }
    }

    double legendBottomH = 0.0;
    double legendRightW = 0.0;
    if (config.showLegend && !legendItems.isEmpty()) {
        if (config.legendOnRight) {
            double widest = 0.0;
            for (const auto& item : legendItems) {
                widest = std::max(widest, kLegendSwatch + kLegendGap + metrics.horizontalAdvance(item.second));
            }
            legendRightW = std::min(widest + 6.0, content.width() * 0.4);
        } else {
            legendBottomH = fh + 10.0;
        }
    }

    QRectF plot = content;
    if (legendRightW > 0.0) {
        plot.setRight(content.right() - legendRightW - 8.0);
    }
    if (legendBottomH > 0.0) {
        plot.setBottom(content.bottom() - legendBottomH - 6.0);
    }
    if (plot.width() < 16.0 || plot.height() < 16.0) {
        painter->restore();
        return;
    }

    // ---- pie and donut --------------------------------------------------------
    if (isPie) {
        const core::ChartSeries& slices = data.series.front();
        double total = 0.0;
        for (const std::optional<double>& value : slices.values) {
            if (value && *value > 0.0) {
                total += *value;
            }
        }
        if (total <= 0.0) {
            drawNote(painter, rect);
            painter->restore();
            return;
        }

        const QPointF centre = plot.center();
        const double radius = std::max(4.0, std::min(plot.width(), plot.height()) / 2.0 - 4.0);
        const double hole = isDonut ? radius * 0.45 : 0.0;
        const QRectF outerRect(centre.x() - radius, centre.y() - radius, radius * 2.0, radius * 2.0);
        const QRectF innerRect(centre.x() - hole, centre.y() - hole, hole * 2.0, hole * 2.0);
        const QPen slicePen(t.cardFill, 2.0); // the white gap between slices

        double angle = -90.0;
        for (int i = 0; i < static_cast<int>(slices.values.size()); ++i) {
            const std::optional<double>& value = slices.values[static_cast<std::size_t>(i)];
            if (!value || *value <= 0.0) {
                continue;
            }
            const double sweep = std::min(*value / total * 360.0, 360.0 - (angle + 90.0));
            QPainterPath slice;
            slice.setFillRule(Qt::OddEvenFill);
            if (sweep >= 360.0 - 0.01) {
                slice.addEllipse(outerRect);
                if (hole > 0.0) {
                    slice.addEllipse(innerRect);
                }
            } else if (isDonut) {
                const double startRad = qDegreesToRadians(angle);
                const double endRad = qDegreesToRadians(angle + sweep);
                slice.moveTo(centre + QPointF(std::cos(startRad), std::sin(startRad)) * radius);
                // QPainterPath::arcTo measures angles with the mathematical
                // y-up convention: negating both mirrors onto screen angles.
                slice.arcTo(outerRect, -angle, -sweep);
                slice.lineTo(centre + QPointF(std::cos(endRad), std::sin(endRad)) * hole);
                slice.arcTo(innerRect, -(angle + sweep), sweep);
                slice.closeSubpath();
            } else {
                slice.moveTo(centre);
                slice.arcTo(outerRect, -angle, -sweep);
                slice.closeSubpath();
            }
            painter->setPen(slicePen);
            painter->setBrush(seriesColor(i, configJson));
            painter->drawPath(slice);

            // Category and percentage outside the slice, when they fit.
            const double mid = angle + sweep / 2.0;
            const double midRad = qDegreesToRadians(mid);
            const QPointF direction(std::cos(midRad), std::sin(midRad));
            const QString name = i < static_cast<int>(data.categories.size())
                ? toQString(data.categories[static_cast<std::size_t>(i)])
                : QString();
            const QString percent = QString::number(*value / total * 100.0, 'g', 3) + QStringLiteral("%");
            const QString text = name.isEmpty() ? percent : name + QLatin1Char(' ') + percent;
            const double textW = metrics.horizontalAdvance(text);
            const QPointF anchor = centre + direction * (radius + 8.0);
            const double left = direction.x() >= 0.0 ? anchor.x() : anchor.x() - textW;
            const double top = anchor.y() - fh / 2.0;
            if (left >= content.left() && left + textW <= content.right() && top >= content.top()
                && top + fh <= content.bottom()) {
                painter->setFont(labelFont);
                painter->setPen(QPen(t.chromeText));
                painter->drawText(QRectF(left, top, textW, fh), Qt::AlignLeft | Qt::AlignVCenter, text);
            }
            angle += sweep;
        }

        drawLegend(painter, legendItems, content, legendBottomH, legendRightW, metrics);
        painter->restore();
        return;
    }

    // ---- scatter: x = first series, y = second (both axes are value axes) -----
    if (isScatter) {
        const core::ChartSeries& xs = data.series.front();
        const bool paired = data.series.size() >= 2;
        const core::ChartSeries& ys = paired ? data.series.at(1) : data.series.front();

        double xLo = std::numeric_limits<double>::max();
        double xHi = std::numeric_limits<double>::lowest();
        double yLo = std::numeric_limits<double>::max();
        double yHi = std::numeric_limits<double>::lowest();
        int pointCount = 0;
        for (int i = 0; i < slotCountFor(data); ++i) {
            const bool hasX = paired
                ? (i < static_cast<int>(xs.values.size()) && xs.values[static_cast<std::size_t>(i)].has_value())
                : true;
            const bool hasY = i < static_cast<int>(ys.values.size()) && ys.values[static_cast<std::size_t>(i)].has_value();
            if (!hasX || !hasY) {
                continue;
            }
            const double x = paired ? xs.values[static_cast<std::size_t>(i)].value_or(0.0) : static_cast<double>(i);
            const double y = ys.values[static_cast<std::size_t>(i)].value_or(0.0);
            xLo = std::min(xLo, x);
            xHi = std::max(xHi, x);
            yLo = std::min(yLo, y);
            yHi = std::max(yHi, y);
            ++pointCount;
        }
        if (pointCount == 0) {
            drawNote(painter, rect);
            painter->restore();
            return;
        }
        if (config.hasYMin && config.hasYMax && config.yMax > config.yMin) {
            yLo = config.yMin;
            yHi = config.yMax;
        }
        if (!(xHi > xLo)) {
            xLo -= 1.0;
            xHi += 1.0;
        }
        if (!(yHi > yLo)) {
            yLo -= 1.0;
            yHi += 1.0;
        }

        double xAxisLo = 0.0;
        double xAxisHi = 0.0;
        double yAxisLo = 0.0;
        double yAxisHi = 0.0;
        const QVector<double> xTicks = niceTicks(xLo, xHi, xAxisLo, xAxisHi);
        const QVector<double> yTicks = niceTicks(yLo, yHi, yAxisLo, yAxisHi);

        double yTickW = 0.0;
        for (double tick : yTicks) {
            yTickW = std::max(yTickW, metrics.horizontalAdvance(tickLabel(tick, config)));
        }
        const double plotLeft = plot.left() + yTickW + 10.0;
        const double plotRight = plot.right();
        const double plotBottom = plot.bottom() - fh - 8.0;
        const double plotTop = plot.top() + 2.0;
        const double plotWidth = plotRight - plotLeft;
        const double plotHeight = plotBottom - plotTop;
        if (plotWidth < 16.0 || plotHeight < 8.0) {
            painter->restore();
            return;
        }
        const auto xOf = [&](double v) {
            return plotLeft + (v - xAxisLo) / (xAxisHi - xAxisLo) * plotWidth;
        };
        const auto yOf = [&](double v) {
            return plotBottom - (v - yAxisLo) / (yAxisHi - yAxisLo) * plotHeight;
        };

        if (config.showGrid) {
            painter->setPen(QPen(QColor("#ECEFF4"), 1.0));
            for (double tick : xTicks) {
                if (tick > xAxisLo + kEpsilon && tick < xAxisHi - kEpsilon) {
                    painter->drawLine(QPointF(xOf(tick), plotTop), QPointF(xOf(tick), plotBottom));
                }
            }
            for (double tick : yTicks) {
                if (tick > yAxisLo + kEpsilon && tick < yAxisHi - kEpsilon) {
                    painter->drawLine(QPointF(plotLeft, yOf(tick)), QPointF(plotRight, yOf(tick)));
                }
            }
        }
        painter->setPen(QPen(t.chromeBorder, 1.0));
        painter->drawLine(QPointF(plotLeft, plotTop), QPointF(plotLeft, plotBottom));
        painter->drawLine(QPointF(plotLeft, plotBottom), QPointF(plotRight, plotBottom));
        painter->setFont(labelFont);
        painter->setPen(QPen(t.chromeText));
        for (double tick : xTicks) {
            painter->drawText(QRectF(xOf(tick) - 40.0, plotBottom + 5.0, 80.0, fh), Qt::AlignHCenter | Qt::AlignTop,
                axisLabel(tick));
        }
        for (double tick : yTicks) {
            const QString label = tickLabel(tick, config);
            const double w = metrics.horizontalAdvance(label);
            painter->drawText(QRectF(plotLeft - 10.0 - w, yOf(tick) - fh / 2.0, w, fh),
                Qt::AlignRight | Qt::AlignVCenter, label);
        }

        const QColor color = seriesColors.first();
        for (int i = 0; i < slotCountFor(data); ++i) {
            const bool hasX = paired
                ? (i < static_cast<int>(xs.values.size()) && xs.values[static_cast<std::size_t>(i)].has_value())
                : true;
            const bool hasY = i < static_cast<int>(ys.values.size()) && ys.values[static_cast<std::size_t>(i)].has_value();
            if (!hasX || !hasY) {
                continue;
            }
            const double x = paired ? xs.values[static_cast<std::size_t>(i)].value_or(0.0) : static_cast<double>(i);
            const double y = ys.values[static_cast<std::size_t>(i)].value_or(0.0);
            const QPointF point(xOf(x), yOf(y));
            painter->setPen(QPen(t.cardFill, 1.2));
            painter->setBrush(color);
            painter->drawEllipse(point, kScatterRadius, kScatterRadius);
            if (config.showDataLabels) {
                painter->setFont(labelFont);
                painter->setPen(QPen(t.chromeText));
                painter->drawText(QRectF(point.x() + 6.0, point.y() - fh, 80.0, fh), Qt::AlignLeft | Qt::AlignVCenter,
                    axisLabel(y));
            }
        }

        drawLegend(painter, legendItems, content, legendBottomH, legendRightW, metrics);
        painter->restore();
        return;
    }

    // ---- the value domain of column / stacked column / bar / line / area ------
    const int slotCount = std::max(slotCountFor(data), static_cast<int>(data.categories.size()));

    double lo = std::numeric_limits<double>::max();
    double hi = std::numeric_limits<double>::lowest();
    auto extend = [&](double value) {
        if (std::isfinite(value)) {
            lo = std::min(lo, value);
            hi = std::max(hi, value);
        }
    };
    if (type == core::Chart::kStackedColumn) {
        for (int i = 0; i < slotCount; ++i) {
            double positive = 0.0;
            double negative = 0.0;
            for (const core::ChartSeries& series : data.series) {
                const double v = seriesValueAt(series, i);
                if (v >= 0.0) {
                    positive += v;
                } else {
                    negative += v;
                }
            }
            extend(positive);
            extend(negative);
        }
    } else {
        for (const core::ChartSeries& series : data.series) {
            for (const std::optional<double>& value : series.values) {
                if (value) {
                    extend(*value);
                }
            }
        }
    }
    if (lo > hi) {
        drawNote(painter, rect);
        painter->restore();
        return;
    }

    const bool includesZero = type == core::Chart::kColumn || type == core::Chart::kStackedColumn || isHorizontalBar
        || type == core::Chart::kArea;
    if (config.hasYMin && config.hasYMax && config.yMax > config.yMin) {
        lo = config.yMin;
        hi = config.yMax;
    } else {
        if (includesZero) {
            lo = std::min(lo, 0.0);
            hi = std::max(hi, 0.0);
        }
        if (config.hasYMin) {
            lo = config.yMin;
        }
        if (config.hasYMax) {
            hi = config.yMax;
        }
        if (!(hi > lo)) {
            hi = lo + 1.0;
        }
    }

    double axisLo = 0.0;
    double axisHi = 0.0;
    const QVector<double> ticks = niceTicks(lo, hi, axisLo, axisHi);
    const double baselineValue = includesZero ? std::clamp(0.0, axisLo, axisHi) : axisLo;

    // ---- horizontal bar: categories on the left, values to the right ----------
    if (isHorizontalBar) {
        double catLabelW = 0.0;
        for (const std::string& category : data.categories) {
            catLabelW = std::max(catLabelW, metrics.horizontalAdvance(toQString(category)));
        }
        catLabelW = std::min(catLabelW + 6.0, plot.width() * 0.35);
        const double barPlotLeft = plot.left() + catLabelW + 8.0;
        const double barPlotRight = plot.right();
        const double barPlotBottom = plot.bottom() - fh - 8.0;
        const double barPlotTop = plot.top() + 2.0;
        const double barPlotWidth = barPlotRight - barPlotLeft;
        const double barPlotHeight = barPlotBottom - barPlotTop;
        if (barPlotWidth < 16.0 || barPlotHeight < 8.0) {
            painter->restore();
            return;
        }
        const auto xOf = [&](double v) {
            return barPlotLeft + (v - axisLo) / (axisHi - axisLo) * barPlotWidth;
        };

        if (config.showGrid) {
            painter->setPen(QPen(QColor("#ECEFF4"), 1.0));
            for (double tick : ticks) {
                if (tick > axisLo + kEpsilon && tick < axisHi - kEpsilon) {
                    painter->drawLine(QPointF(xOf(tick), barPlotTop), QPointF(xOf(tick), barPlotBottom));
                }
            }
        }
        painter->setPen(QPen(t.chromeBorder, 1.0));
        painter->drawLine(QPointF(xOf(baselineValue), barPlotTop), QPointF(xOf(baselineValue), barPlotBottom));
        painter->setFont(labelFont);
        painter->setPen(QPen(t.chromeText));
        for (double tick : ticks) {
            painter->drawText(QRectF(xOf(tick) - 40.0, barPlotBottom + 5.0, 80.0, fh), Qt::AlignHCenter | Qt::AlignTop,
                axisLabel(tick));
        }

        const double rowH = barPlotHeight / static_cast<double>(std::max(slotCount, 1));
        const double barH = std::max(2.0, std::min(rowH * 0.62, 26.0));
        for (int i = 0; i < slotCount; ++i) {
            const double rowTop = barPlotTop + rowH * static_cast<double>(i);
            const double groupH = barH * static_cast<double>(seriesCount);
            for (int s = 0; s < seriesCount; ++s) {
                const double v = seriesValueAt(data.series[static_cast<std::size_t>(s)], i);
                const double y0 = rowTop + (rowH - groupH) / 2.0 + barH * static_cast<double>(s);
                const double x0 = xOf(baselineValue);
                const double x1 = xOf(v);
                const QRectF bar(QPointF(std::min(x0, x1), y0), QPointF(std::max(x0, x1), y0 + barH));
                painter->setPen(Qt::NoPen);
                painter->setBrush(seriesColors.at(s));
                painter->drawPath(roundedEndBar(bar, 3.0, v >= 0.0 ? 1 : 3));
                if (config.showDataLabels) {
                    const QString label = axisLabel(v);
                    const double labelW = metrics.horizontalAdvance(label);
                    painter->setFont(labelFont);
                    painter->setPen(QPen(t.chromeText));
                    if (v >= 0.0) {
                        painter->drawText(QRectF(x1 + 5.0, y0, labelW + 2.0, barH), Qt::AlignLeft | Qt::AlignVCenter,
                            label);
                    } else {
                        painter->drawText(QRectF(x1 - labelW - 7.0, y0, labelW + 2.0, barH),
                            Qt::AlignRight | Qt::AlignVCenter, label);
                    }
                }
            }
            const QString category = i < static_cast<int>(data.categories.size())
                ? toQString(data.categories[static_cast<std::size_t>(i)])
                : QString();
            if (!category.isEmpty()) {
                const QString elided = metrics.elidedText(category, Qt::ElideRight, std::max(8.0, catLabelW));
                painter->setFont(labelFont);
                painter->setPen(QPen(t.chromeText));
                painter->drawText(QRectF(plot.left(), rowTop, catLabelW, rowH), Qt::AlignRight | Qt::AlignVCenter,
                    elided);
            }
        }

        drawLegend(painter, legendItems, content, legendBottomH, legendRightW, metrics);
        painter->restore();
        return;
    }

    // ---- vertical layout shared by column / stacked column / line / area ------
    double tickLabelW = 0.0;
    for (double tick : ticks) {
        tickLabelW = std::max(tickLabelW, metrics.horizontalAdvance(tickLabel(tick, config)));
    }

    const double vPlotLeft = plot.left() + tickLabelW + 10.0;
    const double vPlotRight = plot.right();
    const double vPlotWidth = vPlotRight - vPlotLeft;
    const double slotW = slotCount > 0 ? vPlotWidth / static_cast<double>(slotCount) : vPlotWidth;
    double maxCatW = 0.0;
    for (const std::string& category : data.categories) {
        maxCatW = std::max(maxCatW, metrics.horizontalAdvance(toQString(category)));
    }
    const bool rotateCats = slotCount > 0 && maxCatW > slotW && vPlotWidth > 0.0;
    const double catH = slotCount > 0 ? (rotateCats ? std::min((maxCatW + fh) * 0.72, fh * 3.0) : fh + 3.0) : 0.0;
    const double vPlotBottom = plot.bottom() - (catH > 0.0 ? catH + 4.0 : 0.0);
    const double vPlotTop = plot.top() + 2.0;
    const double vPlotHeight = vPlotBottom - vPlotTop;
    if (vPlotWidth < 16.0 || vPlotHeight < 8.0) {
        painter->restore();
        return;
    }
    const auto yOf = [&](double v) {
        return vPlotBottom - (v - axisLo) / (axisHi - axisLo) * vPlotHeight;
    };
    const auto xOfSlot = [&](int i) {
        return vPlotLeft + slotW * (static_cast<double>(i) + 0.5);
    };
    const double baseY = yOf(baselineValue);

    // Grid, baseline and value tick labels.
    if (config.showGrid) {
        painter->setPen(QPen(QColor("#ECEFF4"), 1.0));
        for (double tick : ticks) {
            if (tick > axisLo + kEpsilon && tick < axisHi - kEpsilon) {
                painter->drawLine(QPointF(vPlotLeft, yOf(tick)), QPointF(vPlotRight, yOf(tick)));
            }
        }
    }
    painter->setPen(QPen(t.chromeBorder, 1.0));
    painter->drawLine(QPointF(vPlotLeft, baseY), QPointF(vPlotRight, baseY));
    painter->setFont(labelFont);
    painter->setPen(QPen(t.chromeText));
    for (double tick : ticks) {
        const QString label = tickLabel(tick, config);
        const double w = metrics.horizontalAdvance(label);
        painter->drawText(QRectF(vPlotLeft - 10.0 - w, yOf(tick) - fh / 2.0, w, fh), Qt::AlignRight | Qt::AlignVCenter,
            label);
    }

    if (type == core::Chart::kColumn) {
        // ---- grouped columns with subtle gap and rounded tops ---------------
        const double groupW = slotW * 0.66;
        const double barGap = seriesCount > 1 ? 3.0 : 0.0;
        const double barW = std::max(2.0,
            seriesCount > 0 ? (groupW - barGap * static_cast<double>(seriesCount - 1)) / static_cast<double>(seriesCount)
                            : groupW);
        const double totalGroupW = barW * static_cast<double>(seriesCount) + barGap * static_cast<double>(std::max(0, seriesCount - 1));
        for (int i = 0; i < slotCount; ++i) {
            for (int s = 0; s < seriesCount; ++s) {
                const double v = seriesValueAt(data.series[static_cast<std::size_t>(s)], i);
                const double x0 = vPlotLeft + slotW * static_cast<double>(i)
                    + (slotW - totalGroupW) / 2.0 + (barW + barGap) * static_cast<double>(s);
                const double yv = yOf(v);
                const QRectF bar(QPointF(x0, std::min(yv, baseY)), QPointF(x0 + barW, std::max(yv, baseY)));
                painter->setPen(Qt::NoPen);
                painter->setBrush(seriesColors.at(s));
                painter->drawPath(roundedEndBar(bar, std::min(4.0, barW / 2.0), v >= 0.0 ? 0 : 2));
                if (config.showDataLabels) {
                    const QString label = axisLabel(v);
                    painter->setFont(labelFont);
                    painter->setPen(QPen(t.chromeText));
                    const QRectF labelRect = v >= 0.0
                        ? QRectF(x0 - 12.0, bar.top() - fh - 3.0, bar.width() + 24.0, fh)
                        : QRectF(x0 - 12.0, bar.bottom() + 3.0, bar.width() + 24.0, fh);
                    painter->drawText(labelRect, Qt::AlignCenter, label);
                }
            }
        }
    } else if (type == core::Chart::kStackedColumn) {
        // ---- stacked columns --------------------------------------------------
        const double barW = std::max(2.0, slotW * 0.5);
        for (int i = 0; i < slotCount; ++i) {
            double stackTop = 0.0;
            for (int s = 0; s < seriesCount; ++s) {
                const double v = seriesValueAt(data.series[static_cast<std::size_t>(s)], i);
                if (v > 0.0) {
                    stackTop += v;
                }
            }
            double positive = 0.0;
            double negative = 0.0;
            for (int s = 0; s < seriesCount; ++s) {
                const double v = seriesValueAt(data.series[static_cast<std::size_t>(s)], i);
                const double from = v >= 0.0 ? positive : negative;
                const double to = from + v;
                if (v >= 0.0) {
                    positive = to;
                } else {
                    negative = to;
                }
                const double y0 = yOf(from);
                const double y1 = yOf(to);
                const double x0 = vPlotLeft + slotW * static_cast<double>(i) + (slotW - barW) / 2.0;
                const QRectF segment(QPointF(x0, std::min(y0, y1)), QPointF(x0 + barW, std::max(y0, y1)));
                const bool rounded = v > 0.0 && to >= stackTop - 1e-9;
                painter->setPen(Qt::NoPen);
                painter->setBrush(seriesColors.at(s));
                painter->drawPath(roundedEndBar(segment, std::min(3.0, barW / 2.0), rounded ? 0 : 4));
                if (rounded && config.showDataLabels) {
                    painter->setFont(labelFont);
                    painter->setPen(QPen(t.chromeText));
                    painter->drawText(
                        QRectF(segment.left() - 12.0, segment.top() - fh - 3.0, segment.width() + 24.0, fh),
                        Qt::AlignCenter, axisLabel(stackTop));
                }
            }
        }
    } else {
        // ---- line and area ----------------------------------------------------
        const bool smooth = config.smoothLines;
        for (int s = 0; s < seriesCount; ++s) {
            const core::ChartSeries& series = data.series[static_cast<std::size_t>(s)];
            QVector<QVector<ChartPoint>> runs;
            appendRuns(series, slotCount,
                [&](int i) {
                    return QPointF(xOfSlot(i), yOf(seriesValueAt(series, i)));
                },
                runs);
            const QColor color = seriesColors.at(s);
            for (const QVector<ChartPoint>& run : runs) {
                QVector<QPointF> points;
                points.reserve(run.size());
                for (const ChartPoint& point : run) {
                    points.append(point.pos);
                }
                const QPainterPath line = polylinePath(points, smooth);
                if (type == core::Chart::kArea) {
                    QPainterPath fill = line;
                    fill.lineTo(points.last().x(), baseY);
                    fill.lineTo(points.first().x(), baseY);
                    fill.closeSubpath();
                    QColor fillColor = color;
                    fillColor.setAlphaF(0.35);
                    painter->setPen(Qt::NoPen);
                    painter->setBrush(fillColor);
                    painter->drawPath(fill);
                }
                QPen pen(color, 2.5);
                pen.setCapStyle(Qt::RoundCap);
                pen.setJoinStyle(Qt::RoundJoin);
                painter->setPen(pen);
                painter->setBrush(Qt::NoBrush);
                painter->drawPath(line);
                painter->setPen(QPen(t.cardFill, 1.2));
                painter->setBrush(color);
                for (const QPointF& point : points) {
                    painter->drawEllipse(point, kPointRadius, kPointRadius);
                }
                if (config.showDataLabels) {
                    painter->setFont(labelFont);
                    painter->setPen(QPen(t.chromeText));
                    for (const ChartPoint& point : run) {
                        painter->drawText(QRectF(point.pos.x() - 40.0, point.pos.y() - fh - 5.0, 80.0, fh),
                            Qt::AlignHCenter, axisLabel(point.value));
                    }
                }
            }
        }
    }

    // ---- category labels under the plot ---------------------------------------
    if (slotCount > 0) {
        painter->setFont(labelFont);
        painter->setPen(QPen(t.chromeText));
        for (int i = 0; i < slotCount; ++i) {
            const QString category = i < static_cast<int>(data.categories.size())
                ? toQString(data.categories[static_cast<std::size_t>(i)])
                : QString();
            if (category.isEmpty()) {
                continue;
            }
            const double cx = xOfSlot(i);
            if (!rotateCats) {
                const QString elided = metrics.elidedText(category, Qt::ElideRight, std::max(8.0, slotW - 2.0));
                painter->drawText(QRectF(cx - slotW / 2.0, vPlotBottom + 5.0, slotW, fh),
                    Qt::AlignHCenter | Qt::AlignVCenter, elided);
            } else {
                const QString elided = metrics.elidedText(category, Qt::ElideRight, maxCatW);
                painter->save();
                painter->translate(cx, vPlotBottom + 6.0);
                painter->rotate(-45.0);
                painter->drawText(QRectF(-maxCatW, 0.0, maxCatW, fh), Qt::AlignRight | Qt::AlignTop, elided);
                painter->restore();
            }
        }
    }

    drawLegend(painter, legendItems, content, legendBottomH, legendRightW, metrics);
    painter->restore();
}

} // namespace ousia::ui
