// Tests for the non-table canvas items: the selection frame helpers, the
// vector chart renderer, the text box / shape / picture items and the factory.

// ChartRenderer.h names QColor without including it; pull it in first.
#include <QColor>

#include "ui/ChartRenderer.h"
#include "ui/ObjectItems.h"
#include "ui/Theme.h"

#include "core/model/CanvasObject.h"
#include "core/model/Chart.h"
#include "core/model/Document.h"

#include <catch2/catch_all.hpp>

#include <QApplication>
#include <QImage>
#include <QPainter>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>
#include <cstdio>

namespace {

using namespace ousia::core;
using namespace ousia::ui;

QApplication& ensureApplication()
{
    static int argc = 1;
    static char name[] = "ousia-objectitem-tests";
    static char* argv[] = {name, nullptr};
    static QApplication application(argc, argv);
    return application;
}

// A canvas object of a type the factory does not know.
class MysteryObject final : public CanvasObject {
public:
    MysteryObject()
        : CanvasObject(static_cast<ObjectType>(77), 1, 1, "mystery")
    {
    }
    std::unique_ptr<CanvasObject> clone() const override { return nullptr; }
};

ChartData sampleData(bool namedCategories = true)
{
    ChartData data;
    data.isValid = true;
    data.sourceName = "Monthly";
    data.categories = namedCategories ? std::vector<std::string>{"Jan", "Feb", "Mar", "Apr"}
                                      : std::vector<std::string>(4, "");
    ChartSeries income;
    income.name = "Income";
    income.values = {12.0, 28.0, 35.0, 22.0};
    ChartSeries expense;
    expense.name = "Expense";
    expense.values = {8.0, 16.0, 24.0, 30.0};
    data.series = {income, expense};
    return data;
}

QImage renderChart(const std::string& type, const std::string& config, const ChartData& data)
{
    ensureApplication();
    QImage image(400, 260, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::white);
    QPainter painter(&image);
    ChartRenderer::paint(&painter, QRectF(0, 0, 400, 260), data, type, config);
    painter.end();
    return image;
}

QImage asArgb(const QImage& image)
{
    return image.convertToFormat(QImage::Format_ARGB32);
}

// Pixels whose colour is within *tolerance* (per channel) of *target*.
long long countPixelsNear(const QImage& image, const QColor& target, const QRect& area, int tolerance)
{
    const QImage img = asArgb(image);
    const QRect clipped = area.intersected(img.rect());
    long long count = 0;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const QRgb rgb = row[x];
            if (std::abs(qRed(rgb) - target.red()) <= tolerance && std::abs(qGreen(rgb) - target.green()) <= tolerance
                && std::abs(qBlue(rgb) - target.blue()) <= tolerance) {
                ++count;
            }
        }
    }
    return count;
}

// Pixels darker than a mean channel value of *threshold*.
long long countDarkPixels(const QImage& image, const QRect& area, int threshold)
{
    const QImage img = asArgb(image);
    const QRect clipped = area.intersected(img.rect());
    long long count = 0;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const QRgb rgb = row[x];
            if ((qRed(rgb) + qGreen(rgb) + qBlue(rgb)) / 3 < threshold) {
                ++count;
            }
        }
    }
    return count;
}

// Pixels whose colour differs between the two images by more than *tolerance*.
long long countDifferingPixels(const QImage& a, const QImage& b, const QRect& area, int tolerance)
{
    if (a.size() != b.size()) {
        return -1;
    }
    const QImage left = asArgb(a);
    const QImage right = asArgb(b);
    const QRect clipped = area.intersected(left.rect());
    long long count = 0;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        const QRgb* rowA = reinterpret_cast<const QRgb*>(left.constScanLine(y));
        const QRgb* rowB = reinterpret_cast<const QRgb*>(right.constScanLine(y));
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const QRgb rgbA = rowA[x];
            const QRgb rgbB = rowB[x];
            if (std::abs(qRed(rgbA) - qRed(rgbB)) > tolerance || std::abs(qGreen(rgbA) - qGreen(rgbB)) > tolerance
                || std::abs(qBlue(rgbA) - qBlue(rgbB)) > tolerance) {
                ++count;
            }
        }
    }
    return count;
}

// The first column from the left that holds a dark pixel.
int firstDarkColumn(const QImage& image, int threshold)
{
    const QImage img = asArgb(image);
    for (int x = 0; x < img.width(); ++x) {
        for (int y = 0; y < img.height(); ++y) {
            const QColor colour = img.pixelColor(x, y);
            const QRgb rgb = colour.rgb();
            if ((qRed(rgb) + qGreen(rgb) + qBlue(rgb)) / 3 < threshold) {
                return x;
            }
        }
    }
    return img.width();
}

QImage paintItem(CanvasObjectItem& item, int width, int height)
{
    ensureApplication();
    QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::white);
    QPainter painter(&image);
    item.paint(&painter, nullptr, nullptr);
    painter.end();
    return image;
}

} // namespace

// ---- selection frame helpers --------------------------------------------------

TEST_CASE("CanvasObjectItem::handleAt hits every handle", "[ui][objectitem]")
{
    ensureApplication();
    const QRectF rect(100, 80, 200, 100);

    SECTION("corners and edges")
    {
        struct Expected {
            QPointF point;
            CanvasObjectItem::Handle handle;
        };
        const double cx = rect.center().x();
        const double cy = rect.center().y();
        const std::vector<Expected> expected{
            {rect.topLeft(), CanvasObjectItem::Handle::TopLeft},
            {{cx, rect.top()}, CanvasObjectItem::Handle::Top},
            {rect.topRight(), CanvasObjectItem::Handle::TopRight},
            {{rect.right(), cy}, CanvasObjectItem::Handle::Right},
            {rect.bottomRight(), CanvasObjectItem::Handle::BottomRight},
            {{cx, rect.bottom()}, CanvasObjectItem::Handle::Bottom},
            {rect.bottomLeft(), CanvasObjectItem::Handle::BottomLeft},
            {{rect.left(), cy}, CanvasObjectItem::Handle::Left},
        };
        for (const Expected& e : expected) {
            INFO("point " << e.point.x() << "," << e.point.y());
            REQUIRE(CanvasObjectItem::handleAt(rect, e.point) == e.handle);
        }
    }

    SECTION("rotate handle and misses")
    {
        REQUIRE(CanvasObjectItem::handleAt(rect, CanvasObjectItem::rotateHandleRect(rect).center())
            == CanvasObjectItem::Handle::Rotate);
        REQUIRE(CanvasObjectItem::handleAt(rect, rect.center()) == CanvasObjectItem::Handle::None);
        REQUIRE(CanvasObjectItem::handleAt(rect, rect.center() + QPointF(40, 20)) == CanvasObjectItem::Handle::None);
        REQUIRE(CanvasObjectItem::handleAt(rect, rect.topLeft() - QPointF(100, 100)) == CanvasObjectItem::Handle::None);
        // Just outside a handle still grabs it within the tolerance.
        REQUIRE(CanvasObjectItem::handleAt(rect, rect.topLeft() + QPointF(6, 0)) == CanvasObjectItem::Handle::TopLeft);
        REQUIRE(CanvasObjectItem::handleAt(rect, rect.topLeft() + QPointF(20, 0)) == CanvasObjectItem::Handle::None);
        // The rotate handle is a circle of radius kHandleSize / 2.
        const QPointF centre = CanvasObjectItem::rotateHandleRect(rect).center();
        REQUIRE(CanvasObjectItem::handleAt(rect, centre + QPointF(7, 0)) == CanvasObjectItem::Handle::Rotate);
        REQUIRE(CanvasObjectItem::handleAt(rect, centre + QPointF(20, 0)) == CanvasObjectItem::Handle::None);
    }
}

TEST_CASE("CanvasObjectItem::handleRects lays out eight handles", "[ui][objectitem]")
{
    ensureApplication();
    const QRectF rect(0, 0, 120, 80);
    const QVector<QRectF> rects = CanvasObjectItem::handleRects(rect);
    REQUIRE(rects.size() == 8);
    for (const QRectF& handle : rects) {
        REQUIRE(handle.width() == Catch::Approx(CanvasObjectItem::kHandleSize));
        REQUIRE(handle.height() == Catch::Approx(CanvasObjectItem::kHandleSize));
    }
    REQUIRE(rects.at(0).center().x() == Catch::Approx(rect.left()));
    REQUIRE(rects.at(0).center().y() == Catch::Approx(rect.top()));
    REQUIRE(rects.at(1).center().y() == Catch::Approx(rect.top()));
    REQUIRE(rects.at(2).center().x() == Catch::Approx(rect.right()));
    REQUIRE(rects.at(2).center().y() == Catch::Approx(rect.top()));
    REQUIRE(rects.at(3).center().x() == Catch::Approx(rect.right()));
    REQUIRE(rects.at(4).center().x() == Catch::Approx(rect.right()));
    REQUIRE(rects.at(4).center().y() == Catch::Approx(rect.bottom()));
    REQUIRE(rects.at(5).center().y() == Catch::Approx(rect.bottom()));
    REQUIRE(rects.at(6).center().x() == Catch::Approx(rect.left()));
    REQUIRE(rects.at(6).center().y() == Catch::Approx(rect.bottom()));
    REQUIRE(rects.at(7).center().x() == Catch::Approx(rect.left()));

    const QRectF rotate = CanvasObjectItem::rotateHandleRect(rect);
    REQUIRE(rotate.center().x() == Catch::Approx(rect.center().x()));
    REQUIRE(rotate.center().y() == Catch::Approx(rect.top() - CanvasObjectItem::kRotateHandleDistance));
}

TEST_CASE("CanvasObjectItem::dragged resizes from handles", "[ui][objectitem]")
{
    ensureApplication();
    const QRectF rect(100, 80, 200, 100);
    using H = CanvasObjectItem::Handle;

    SECTION("corner drags fix the opposite corner")
    {
        const QRectF result = CanvasObjectItem::dragged(rect, H::TopLeft, rect.topLeft(), rect.topLeft() - QPointF(20, 30));
        REQUIRE(result.topLeft() == QPointF(80, 50));
        REQUIRE(result.bottomRight() == rect.bottomRight());
        REQUIRE(result.width() == Catch::Approx(220));
        REQUIRE(result.height() == Catch::Approx(130));

        const QRectF grown = CanvasObjectItem::dragged(rect, H::BottomRight, rect.bottomRight(),
            rect.bottomRight() + QPointF(50, 25));
        REQUIRE(grown.topLeft() == rect.topLeft());
        REQUIRE(grown.width() == Catch::Approx(250));
        REQUIRE(grown.height() == Catch::Approx(125));
    }

    SECTION("edge drags change one dimension")
    {
        const QRectF top = CanvasObjectItem::dragged(rect, H::Top, QPointF(rect.center().x(), rect.top()),
            QPointF(rect.center().x() + 25, rect.top() - 15));
        REQUIRE(top.top() == Catch::Approx(rect.top() - 15));
        REQUIRE(top.left() == Catch::Approx(rect.left()));
        REQUIRE(top.right() == Catch::Approx(rect.right()));
        REQUIRE(top.bottom() == Catch::Approx(rect.bottom()));

        const QRectF right = CanvasObjectItem::dragged(rect, H::Right, QPointF(rect.right(), rect.center().y()),
            QPointF(rect.right() + 40, rect.center().y() + 30));
        REQUIRE(right.right() == Catch::Approx(rect.right() + 40));
        REQUIRE(right.top() == Catch::Approx(rect.top()));
        REQUIRE(right.height() == Catch::Approx(rect.height()));
    }

    SECTION("keepAspect scales about the opposite corner or edge midpoint")
    {
        // 200x100 has an aspect of 2. Dragging the right edge widens to 250 and
        // the height follows to 125, centred on the same middle.
        const QRectF right = CanvasObjectItem::dragged(rect, H::Right, QPointF(rect.right(), rect.center().y()),
            QPointF(rect.right() + 50, rect.center().y()), true);
        REQUIRE(right.left() == Catch::Approx(rect.left()));
        REQUIRE(right.width() == Catch::Approx(250));
        REQUIRE(right.height() == Catch::Approx(125));
        REQUIRE(right.center().y() == Catch::Approx(rect.center().y()));
        REQUIRE(right.width() / right.height() == Catch::Approx(2.0));

        const QRectF bottom = CanvasObjectItem::dragged(rect, H::Bottom, QPointF(rect.center().x(), rect.bottom()),
            QPointF(rect.center().x(), rect.bottom() + 50), true);
        REQUIRE(bottom.height() == Catch::Approx(150));
        REQUIRE(bottom.width() == Catch::Approx(300));
        REQUIRE(bottom.center().x() == Catch::Approx(rect.center().x()));
        REQUIRE(bottom.top() == Catch::Approx(rect.top()));

        const QRectF corner = CanvasObjectItem::dragged(rect, H::TopLeft, rect.topLeft(), rect.topLeft() + QPointF(40, 0),
            true);
        REQUIRE(corner.bottomRight() == rect.bottomRight());
        REQUIRE(corner.width() == Catch::Approx(160));
        REQUIRE(corner.height() == Catch::Approx(80));
        REQUIRE(corner.width() / corner.height() == Catch::Approx(2.0));
    }

    SECTION("minimum size is enforced")
    {
        // Dragging the top-left far past the bottom-right corner clamps both
        // dimensions to kMinimumSize with the opposite corner fixed.
        const QRectF clamped = CanvasObjectItem::dragged(rect, H::TopLeft, rect.topLeft(),
            rect.bottomRight() + QPointF(50, 50));
        REQUIRE(clamped.bottomRight() == rect.bottomRight());
        REQUIRE(clamped.width() == Catch::Approx(CanvasObjectItem::kMinimumSize));
        REQUIRE(clamped.height() == Catch::Approx(CanvasObjectItem::kMinimumSize));
    }

    SECTION("constrainAxis allows only the larger component")
    {
        const QRectF wide = CanvasObjectItem::dragged(rect, H::TopRight, rect.topRight(),
            rect.topRight() + QPointF(50, 10), false, true);
        REQUIRE(wide.width() == Catch::Approx(rect.width() + 50));
        REQUIRE(wide.height() == Catch::Approx(rect.height()));

        // The larger component is vertical; dragging the top edge upwards
        // grows the height.
        const QRectF tall = CanvasObjectItem::dragged(rect, H::TopRight, rect.topRight(),
            rect.topRight() + QPointF(10, -50), false, true);
        REQUIRE(tall.width() == Catch::Approx(rect.width()));
        REQUIRE(tall.height() == Catch::Approx(rect.height() + 50));
    }

    SECTION("no handle leaves the rectangle alone")
    {
        REQUIRE(CanvasObjectItem::dragged(rect, H::None, rect.topLeft(), rect.bottomRight()) == rect);
        REQUIRE(CanvasObjectItem::dragged(rect, H::Rotate, rect.topLeft(), rect.bottomRight()) == rect);
    }
}

// ---- shapes -------------------------------------------------------------------

TEST_CASE("ShapeItem::shapePath builds every shape kind", "[ui][objectitem]")
{
    ensureApplication();
    const QRectF rect(0, 0, 100, 80);
    for (const std::string_view kind : {"rect", "rounded_rect", "ellipse", "triangle", "diamond", "arrow", "line",
             "star"}) {
        CAPTURE(kind);
        const QPainterPath path = ShapeItem::shapePath(kind, rect, 8.0);
        REQUIRE_FALSE(path.isEmpty());
        const QRectF bounds = path.boundingRect();
        REQUIRE(bounds.left() >= rect.left() - 0.001);
        REQUIRE(bounds.top() >= rect.top() - 0.001);
        REQUIRE(bounds.right() <= rect.right() + 0.001);
        REQUIRE(bounds.bottom() <= rect.bottom() + 0.001);
    }

    SECTION("specific geometry")
    {
        const QPainterPath line = ShapeItem::shapePath("line", rect, 8.0);
        REQUIRE(line.boundingRect().height() == Catch::Approx(0).margin(0.001));
        REQUIRE(line.boundingRect().width() == Catch::Approx(rect.width()));

        const QPainterPath arrow = ShapeItem::shapePath("arrow", rect, 8.0);
        REQUIRE(arrow.boundingRect() == rect);

        const QPainterPath star = ShapeItem::shapePath("star", rect, 8.0);
        // A point-up star: top point at R above the centre, the two lower
        // outer points at sin(54°)·R below, x-extremes at cos(18°)·R. The star
        // is centred on its circumcircle, so the bounding box sits lower.
        const double outer = rect.height() / 2.0;
        REQUIRE(star.boundingRect().height()
            == Catch::Approx(outer * (1.0 + std::sin(qDegreesToRadians(54.0)))));
        REQUIRE(star.boundingRect().width() == Catch::Approx(2.0 * outer * std::cos(qDegreesToRadians(18.0))));
        REQUIRE(star.boundingRect().center().x() == Catch::Approx(rect.center().x()));
        REQUIRE(star.boundingRect().center().y()
            == Catch::Approx(rect.center().y() - outer * (1.0 - std::sin(qDegreesToRadians(54.0))) / 2.0));

        const QPainterPath rounded = ShapeItem::shapePath("rounded_rect", rect, 8.0);
        REQUIRE(rounded.boundingRect() == rect);
    }

    SECTION("unknown kinds give an empty path")
    {
        REQUIRE(ShapeItem::shapePath("hexagon", rect, 8.0).isEmpty());
        REQUIRE(ShapeItem::shapePath("", rect, 8.0).isEmpty());
    }
}

// ---- chart renderer ------------------------------------------------------------

TEST_CASE("ChartRenderer paints all eight chart types", "[ui][objectitem]")
{
    ensureApplication();
    // The legend is off so the first-series ink can only come from the marks.
    const std::string config = R"({"colors":["#E5484D","#22A06B"],"showDataLabels":true,"showLegend":false})";
    const ChartData data = sampleData();
    const QColor firstSeries(0xE5, 0x48, 0x4D);

    const std::vector<std::string> types = {"column", "stacked_column", "bar", "line", "area", "pie", "donut",
        "scatter"};
    std::vector<QImage> images;
    for (const std::string& type : types) {
        CAPTURE(type);
        const QImage image = renderChart(type, config, data);
        REQUIRE(countPixelsNear(image, firstSeries, image.rect(), 25) > 0);
        images.push_back(image);
    }

    for (std::size_t a = 0; a < images.size(); ++a) {
        for (std::size_t b = a + 1; b < images.size(); ++b) {
            INFO(types[a] << " vs " << types[b]);
            REQUIRE_FALSE(images[a] == images[b]);
        }
    }
}

TEST_CASE("ChartRenderer paints the empty-data note", "[ui][objectitem]")
{
    ensureApplication();
    const QImage image = renderChart("column", "{}", ChartData{});
    const QRect middleBand(0, 100, 400, 60);
    REQUIRE(countDarkPixels(image, middleBand, 170) > 0);
}

TEST_CASE("ChartRenderer honours showLegend", "[ui][objectitem]")
{
    ensureApplication();
    const ChartData data = sampleData(false); // no category labels under the plot
    const QImage withLegend = renderChart("column", R"({"colors":["#E5484D","#22A06B"]})", data);
    const QImage withoutLegend = renderChart("column", R"({"colors":["#E5484D","#22A06B"],"showLegend":false})", data);

    const QRect band(0, 232, 400, 28);
    REQUIRE(countDarkPixels(withLegend, band, 170) > 0);
    REQUIRE(countDifferingPixels(withLegend, withoutLegend, band, 8) >= 20);
}

TEST_CASE("ChartRenderer::axisLabel shortens numbers", "[ui][objectitem]")
{
    ensureApplication();
    REQUIRE(ChartRenderer::axisLabel(0.0) == QLatin1String("0"));
    REQUIRE(ChartRenderer::axisLabel(12.5) == QLatin1String("12.5"));
    REQUIRE(ChartRenderer::axisLabel(1500.0) == QLatin1String("1.5k"));
    REQUIRE(ChartRenderer::axisLabel(2500000.0) == QLatin1String("2.5M"));
}

TEST_CASE("ChartRenderer::seriesColor cycles and honours config colours", "[ui][objectitem]")
{
    ensureApplication();
    const QVector<QColor>& palette = Theme::chartPalette();
    REQUIRE(ChartRenderer::seriesColor(0, "{}") == palette.at(0));
    REQUIRE(ChartRenderer::seriesColor(3, "{}") == palette.at(3));
    REQUIRE(ChartRenderer::seriesColor(8, "{}") == palette.at(0));
    REQUIRE(ChartRenderer::seriesColor(10, "{}") == palette.at(2));

    const std::string config = R"({"colors":["#112233","#445566"]})";
    REQUIRE(ChartRenderer::seriesColor(0, config) == QColor(0x11, 0x22, 0x33));
    REQUIRE(ChartRenderer::seriesColor(1, config) == QColor(0x44, 0x55, 0x66));
    // Beyond the configured colours the theme palette cycles on.
    REQUIRE(ChartRenderer::seriesColor(2, config) == palette.at(2));
}

// ---- items ----------------------------------------------------------------------

TEST_CASE("CanvasObjectItem syncs geometry and rotation from the model", "[ui][objectitem]")
{
    ensureApplication();
    TextBox box(7, 3, "note");
    box.setBounds({30, 40, 120, 60});
    box.setRotation(15);
    TextBoxItem item(box);
    item.syncFromModel();
    REQUIRE(item.pos() == QPointF(30, 40));
    REQUIRE(item.rotation() == Catch::Approx(15.0));
    REQUIRE(item.objectRect() == QRectF(0, 0, 120, 60));
    REQUIRE(item.id() == box.id());
}

TEST_CASE("CanvasObjectItem::boundingRect grows when the frame is shown", "[ui][objectitem]")
{
    ensureApplication();
    Shape shape(1, 1, "badge");
    shape.setBounds({0, 0, 90, 60});
    ShapeItem item(shape);
    item.syncFromModel();
    const QRectF hidden = item.boundingRect();
    item.setFrameShown(true);
    const QRectF shown = item.boundingRect();
    REQUIRE(item.isFrameShown());
    REQUIRE(shown.contains(hidden));
    REQUIRE(shown.top() < hidden.top()); // room for the rotate handle
    REQUIRE(shown.width() == Catch::Approx(hidden.width()));
}

TEST_CASE("TextBoxItem aligns and weights text", "[ui][objectitem]")
{
    ensureApplication();

    TextBox left(1, 1, "note");
    left.text = "Hello ousia";
    left.fontSize = 14;
    left.setBounds({0, 0, 320, 80});
    left.alignment = "left";
    TextBoxItem leftItem(left);
    leftItem.syncFromModel();
    const QImage leftImage = paintItem(leftItem, 340, 100);

    TextBox right(2, 1, "note");
    right.text = "Hello ousia";
    right.fontSize = 14;
    right.setBounds({0, 0, 320, 80});
    right.alignment = "right";
    TextBoxItem rightItem(right);
    rightItem.syncFromModel();
    const QImage rightImage = paintItem(rightItem, 340, 100);

    REQUIRE(countDarkPixels(leftImage, leftImage.rect(), 170) > 0);
    REQUIRE(firstDarkColumn(leftImage, 170) < firstDarkColumn(rightImage, 170));

    TextBox bold(3, 1, "note");
    bold.text = "Hello ousia";
    bold.fontSize = 14;
    bold.setBounds({0, 0, 320, 80});
    bold.bold = true;
    TextBoxItem boldItem(bold);
    boldItem.syncFromModel();
    const QImage boldImage = paintItem(boldItem, 340, 100);
    REQUIRE(countDarkPixels(boldImage, boldImage.rect(), 170) >= countDarkPixels(leftImage, leftImage.rect(), 170));
}

TEST_CASE("ImageItem loads and caches through the loader", "[ui][objectitem]")
{
    ensureApplication();
    Image model(1, 1, "photo");
    model.sha256 = "abc123";
    model.setBounds({0, 0, 200, 150});
    ImageItem item(model);
    item.syncFromModel();

    int calls = 0;
    item.setImageLoader([&calls](std::string_view) {
        ++calls;
        QImage picture(80, 60, QImage::Format_ARGB32);
        picture.fill(Qt::red);
        return std::optional<QImage>(picture);
    });

    const std::optional<QImage> first = item.image();
    REQUIRE(first.has_value());
    REQUIRE(calls == 1);
    REQUIRE(item.image().has_value());
    REQUIRE(calls == 1); // cached
    paintItem(item, 220, 170);
    paintItem(item, 220, 170);
    REQUIRE(calls == 1); // paints reuse the cache

    item.invalidateImage();
    REQUIRE(item.image().has_value());
    REQUIRE(calls == 2); // reloaded after invalidation

    SECTION("missing picture shows the placeholder")
    {
        item.setImageLoader([](std::string_view) { return std::optional<QImage>{}; });
        REQUIRE_FALSE(item.image().has_value());
        const QImage placeholder = paintItem(item, 220, 170);
        // The dashed frame and the glyph leave ink on the white background.
        REQUIRE(countDarkPixels(placeholder, placeholder.rect(), 200) > 0);
    }
}

TEST_CASE("createCanvasItem builds the matching item", "[ui][objectitem]")
{
    ensureApplication();
    DocumentModel document;
    document.addSheet();

    auto& text = document.addObject(std::make_unique<TextBox>(0, 0, "note"));
    REQUIRE(dynamic_cast<TextBoxItem*>(createCanvasItem(document, text).get()) != nullptr);

    auto& chart = document.addObject(std::make_unique<Chart>(0, 0, "trend"));
    REQUIRE(dynamic_cast<ChartItem*>(createCanvasItem(document, chart).get()) != nullptr);

    auto& shape = document.addObject(std::make_unique<Shape>(0, 0, "badge"));
    REQUIRE(dynamic_cast<ShapeItem*>(createCanvasItem(document, shape).get()) != nullptr);

    auto& image = document.addObject(std::make_unique<Image>(0, 0, "photo"));
    REQUIRE(dynamic_cast<ImageItem*>(createCanvasItem(document, image).get()) != nullptr);

    MysteryObject mystery;
    REQUIRE(createCanvasItem(document, mystery) == nullptr);
}

TEST_CASE("ChartItem paints its card with resolved chart data", "[ui][objectitem]")
{
    ensureApplication();
    DocumentModel document;
    const auto& sheet = document.addSheet();

    auto& table = document.addTable(sheet.id, "Monthly", 0, 0, 4, 3);
    document.cellAtPos(table.id(), 0, 0).value = CellValue::text("");
    document.cellAtPos(table.id(), 0, 1).value = CellValue::text("Income");
    document.cellAtPos(table.id(), 0, 2).value = CellValue::text("Expense");
    const char* months[] = {"Jan", "Feb", "Mar"};
    const double income[] = {12.0, 28.0, 35.0};
    const double expense[] = {8.0, 16.0, 24.0};
    for (int r = 1; r <= 3; ++r) {
        document.cellAtPos(table.id(), r, 0).value = CellValue::text(months[r - 1]);
        document.cellAtPos(table.id(), r, 1).value = CellValue::number(income[r - 1]);
        document.cellAtPos(table.id(), r, 2).value = CellValue::number(expense[r - 1]);
    }

    auto& chart = document.addObject(std::make_unique<Chart>(0, 0, "Cash Flow Trend"));
    chart.chartType = "column";
    chart.title = "Cash Flow Trend";
    ChartSource source;
    source.tableId = table.id();
    source.startRowId = table.rowIdAt(0);
    source.endRowId = table.rowIdAt(3);
    source.startColId = table.colIdAt(0);
    source.endColId = table.colIdAt(2);
    setChartSource(chart, source);

    const ChartData resolved = resolveChartData(document, chart);
    REQUIRE(resolved.isValid);
    REQUIRE(resolved.categories == std::vector<std::string>{"Jan", "Feb", "Mar"});
    REQUIRE(resolved.series.size() == 2);
    REQUIRE(resolved.series.at(0).name == "Income");
    REQUIRE(resolved.series.at(0).values == std::vector<std::optional<double>>{12.0, 28.0, 35.0});

    auto item = createCanvasItem(document, chart);
    auto* chartItem = dynamic_cast<ChartItem*>(item.get());
    REQUIRE(chartItem != nullptr);
    chartItem->syncFromModel();
    const QImage card = paintItem(*chartItem, 340, 240);
    // The card, the bold title and the bars leave plenty of ink.
    REQUIRE(countDarkPixels(card, card.rect(), 170) > 50);
    REQUIRE(countPixelsNear(card, theme().cardFill, card.rect(), 8) > 1000);
}
