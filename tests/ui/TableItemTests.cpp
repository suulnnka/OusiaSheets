// Tests for ui::TableGraphicsItem: geometry over the prefix-sum axis metrics,
// hit testing of the zones and controls, displayText and the painting passes.
#include <catch2/catch_all.hpp>

#include "core/model/Cell.h"
#include "core/model/Document.h"
#include "core/model/QueryTable.h"
#include "core/model/Style.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"
#include "core/types/ErrorCode.h"
#include "ui/TableGraphicsItem.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QPainter>
#include <QStyleOptionGraphicsItem>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace ousia;
using Catch::Approx;
using namespace ousia::core;
using namespace ousia::ui;

namespace {

QApplication& testApp()
{
    static int argc = 1;
    static char name[] = "test";
    static char* argv[] = {name, nullptr};
    static QApplication application(argc, argv);
    return application;
}

// One fresh document with a small table; a QApplication exists before any item.
struct Fixture {
    DocumentModel model;
    EntityId sheetId;
    EntityId tableId;

    explicit Fixture(int rows = 6, int cols = 4)
    {
        testApp();
        model.resetToNew();
        sheetId = model.sheets().front().id;
        tableId = model.addTable(sheetId, "Data", 100.0, 80.0, rows, cols).id();
    }

    Table& table() { return *model.tableById(tableId); }
};

bool colourClose(const QColor& a, const QColor& b, int tolerance)
{
    if (!a.isValid() || !b.isValid()) {
        return false;
    }
    return std::abs(a.red() - b.red()) <= tolerance && std::abs(a.green() - b.green()) <= tolerance
        && std::abs(a.blue() - b.blue()) <= tolerance;
}

// A painted image plus the item coordinate of its pixel (0, 0), so that
// assertions can sample by item coordinates.
struct Rendered {
    QImage image;
    QPointF offset;

    QColor pixel(double x, double y) const
    {
        const int px = static_cast<int>(std::lround(x - offset.x()));
        const int py = static_cast<int>(std::lround(y - offset.y()));
        if (px < 0 || py < 0 || px >= image.width() || py >= image.height()) {
            return {};
        }
        return image.pixelColor(px, py);
    }

    bool hasPixelNear(const QRectF& region, const QColor& target, int tolerance) const
    {
        const int x1 = std::max(0, static_cast<int>(std::floor(region.left() - offset.x())));
        const int y1 = std::max(0, static_cast<int>(std::floor(region.top() - offset.y())));
        const int x2 = std::min(image.width() - 1, static_cast<int>(std::ceil(region.right() - offset.x())));
        const int y2 = std::min(image.height() - 1, static_cast<int>(std::ceil(region.bottom() - offset.y())));
        for (int py = y1; py <= y2; ++py) {
            for (int px = x1; px <= x2; ++px) {
                if (colourClose(image.pixelColor(px, py), target, tolerance)) {
                    return true;
                }
            }
        }
        return false;
    }

    bool hasDarkPixel(const QRectF& region, int threshold = 120) const
    {
        const int x1 = std::max(0, static_cast<int>(std::floor(region.left() - offset.x())));
        const int y1 = std::max(0, static_cast<int>(std::floor(region.top() - offset.y())));
        const int x2 = std::min(image.width() - 1, static_cast<int>(std::ceil(region.right() - offset.x())));
        const int y2 = std::min(image.height() - 1, static_cast<int>(std::ceil(region.bottom() - offset.y())));
        for (int py = y1; py <= y2; ++py) {
            for (int px = x1; px <= x2; ++px) {
                const QColor color = image.pixelColor(px, py);
                if (qGray(color.red(), color.green(), color.blue()) < threshold) {
                    return true;
                }
            }
        }
        return false;
    }
};

// Paints the item for *exposed* (item coordinates) into an image of exactly
// that size, translated so that the exposed rectangle starts at (1, 1).
Rendered renderItem(TableGraphicsItem& item, const QRectF& exposed)
{
    QImage image(static_cast<int>(std::ceil(exposed.width())) + 2,
        static_cast<int>(std::ceil(exposed.height())) + 2, QImage::Format_ARGB32_Premultiplied);
    image.fill(theme().canvasBackground);
    QPainter painter(&image);
    painter.translate(-exposed.topLeft() + QPointF(1.0, 1.0));
    QStyleOptionGraphicsItem option;
    option.exposedRect = exposed;
    item.paint(&painter, &option, nullptr);
    painter.end();
    return Rendered{std::move(image), exposed.topLeft() - QPointF(1.0, 1.0)};
}

Rendered render(TableGraphicsItem& item)
{
    return renderItem(item, item.boundingRect());
}

QColor themeColour(const std::string& text, const QColor& fallback)
{
    return Theme::color(text, fallback);
}

} // namespace

// ---- geometry ------------------------------------------------------------------

TEST_CASE("Table item geometry builds prefix sums from the grid", "[ui][tableitem]")
{
    Fixture f(6, 4);
    TableGraphicsItem item(f.model, f.table());
    item.syncGeometry();

    CHECK(item.contentWidth() == Approx(4 * 108.0));
    CHECK(item.contentHeight() == Approx(6 * 26.0));
    CHECK(item.rowTop(0) == 0.0);
    CHECK(item.rowTop(1) == Approx(26.0));
    CHECK(item.rowTop(3) == Approx(78.0));
    CHECK(item.rowTop(6) == Approx(156.0)); // one past the last row
    CHECK(item.columnLeft(0) == 0.0);
    CHECK(item.columnLeft(3) == Approx(324.0));
    CHECK(item.columnLeft(4) == Approx(432.0));
    CHECK(item.rowHeight(2) == Approx(26.0));
    CHECK(item.rowHeight(-1) == -1.0);
    CHECK(item.rowHeight(99) == -1.0);
    CHECK(item.columnWidth(1) == Approx(108.0));
    CHECK(item.columnWidth(4) == -1.0);
    CHECK(item.isRowVisible(3));
    CHECK_FALSE(item.isColumnVisible(9));
    CHECK(item.cellAreaRect() == QRectF(0.0, 0.0, 432.0, 156.0));
    CHECK(item.rowAt(30.0) == 1);
    CHECK(item.rowAt(-5.0) == -1);
    CHECK(item.rowAt(200.0) == -1);
    CHECK(item.columnAt(150.0) == 1);
    CHECK(item.columnAt(500.0) == -1);
}

TEST_CASE("Hidden rows and columns collapse and shift what follows", "[ui][tableitem]")
{
    Fixture f(6, 4);
    DocumentModel& model = f.model;
    TableGraphicsItem item(model, f.table());
    item.syncGeometry();

    model.setRowHidden(f.tableId, 1, true);
    model.setColumnHidden(f.tableId, 2, true);
    item.syncGeometry();

    CHECK(item.rowHeight(1) == 0.0);
    CHECK(item.rowTop(1) == Approx(26.0));
    CHECK(item.rowTop(2) == Approx(26.0)); // the hidden row costs nothing
    CHECK(item.rowTop(3) == Approx(52.0));
    CHECK(item.contentHeight() == Approx(5 * 26.0));
    CHECK_FALSE(item.isRowVisible(1));
    CHECK(item.columnWidth(2) == 0.0);
    CHECK(item.columnLeft(3) == Approx(2 * 108.0));
    CHECK(item.contentWidth() == Approx(3 * 108.0));
    CHECK(item.columnAt(220.0) == 3); // the point right of the hidden column
    CHECK(item.columnAt(150.0) == 1);
    CHECK(item.cellRect(3, 3) == QRectF(216.0, 52.0, 108.0, 26.0));

    // Visible ranges never start or end inside a hidden run.
    auto rows = item.visibleRows(26.0, 52.0); // starts at the boundary under the hidden row
    CHECK(rows.first == 2);
    CHECK(rows.second == 2);
    rows = item.visibleRows(10.0, 30.0);
    CHECK(rows.first == 0);
    CHECK(rows.second == 2); // row 1 is hidden in between
    auto cols = item.visibleColumns(200.0, 250.0); // overlaps the hidden column and both neighbours
    CHECK(cols.first == 1);
    CHECK(cols.second == 3);
    cols = item.visibleColumns(216.0, 250.0); // starts at the boundary inside the hidden run
    CHECK(cols.first == 3);
    CHECK(cols.second == 3);
    cols = item.visibleColumns(0.0, item.contentWidth());
    CHECK(cols.first == 0);
    CHECK(cols.second == 3);
    auto none = item.visibleRows(item.contentHeight() + 10.0, item.contentHeight() + 20.0);
    CHECK(none.first == 1);
    CHECK(none.second == 0);
}

TEST_CASE("Merged cells span their block in cellRect", "[ui][tableitem]")
{
    Fixture f(6, 4);
    REQUIRE(f.model.mergeCells(f.tableId, 1, 1, 2, 2));
    TableGraphicsItem item(f.model, f.table());
    item.syncGeometry();

    const QRectF block = item.cellRect(1, 1);
    CHECK(block == QRectF(108.0, 26.0, 216.0, 52.0));
    CHECK(item.cellRect(1, 2) == block);
    CHECK(item.cellRect(2, 1) == block);
    CHECK(item.cellRect(2, 2) == block);
    CHECK(item.cellRect(0, 0) == QRectF(0.0, 0.0, 108.0, 26.0)); // untouched cell
    CHECK(item.rangeRect(CellRange{1, 1, 2, 2}) == block);
    CHECK(item.rangeRect(CellRange{0, 0, 5, 3}) == item.cellAreaRect());
}

TEST_CASE("The frame reserves the band of the tabs, and an active table its handles", "[ui][tableitem]")
{
    Fixture f(6, 4);
    TableGraphicsItem item(f.model, f.table());
    item.syncGeometry();
    const double cw = item.contentWidth();
    const double ch = item.contentHeight();
    const auto& chrome = item.chrome();
    const double gap = chrome.gap;
    const double title = chrome.titleHeight;
    const double axisHeight = chrome.axisHeight;
    const double axisWidth = chrome.axisWidth;
    const double top = -(title + gap + axisHeight);
    const double left = -(gap + axisWidth);

    // Idle: the cell area, a gap all round, the band the tabs take while they
    // show — kept free while they are hidden, so that nothing moves when they
    // come — and the row of the name, which every table shows.
    const QRectF idleFrame(left, top, cw + gap - left, ch + gap - top);
    CHECK(idleFrame == QRectF(-49.0, -59.0, cw + 54.0, ch + 64.0));
    CHECK(item.frameRect() == idleFrame);
    CHECK(item.boundingRect() == idleFrame);
    CHECK(item.titleTextRect() == QRectF(0.0, top, cw, title));
    CHECK(item.titleRect().isEmpty()); // no handle row: nothing to drag the table by
    CHECK(item.columnAxisRect().isEmpty()); // the tabs are hidden
    CHECK(item.rowAxisRect().isEmpty());
    CHECK(item.columnStripRect(0).isEmpty());
    CHECK(item.rowStripRect(0).isEmpty());
    CHECK(item.formulaBadgeRect(0).isEmpty());
    CHECK(item.moveHandleRect().isEmpty());
    CHECK(item.addColumnHandleRect().isEmpty());
    CHECK(item.addRowHandleRect().isEmpty());
    CHECK(item.addCornerHandleRect().isEmpty());
    const QRectF idleBounds = item.boundingRect();

    // The tabs are detached from the table by the gap, inside the band.
    item.setHovered(true);
    CHECK(item.columnAxisRect() == QRectF(left, -(gap + axisHeight), cw - left, axisHeight));
    CHECK(item.rowAxisRect() == QRectF(left, 0.0, axisWidth, ch));
    CHECK(item.columnStripRect(1) == QRectF(109.0, -(gap + axisHeight), 106.0, axisHeight));
    CHECK(item.rowStripRect(1) == QRectF(left, 27.0, axisWidth, 24.0));
    for (int c = 0; c < 4; ++c) {
        CHECK(item.columnStripRect(c).bottom() < 0.0);
    }
    for (int r = 0; r < 6; ++r) {
        CHECK(item.rowStripRect(r).right() < 0.0);
    }
    CHECK(item.columnStripRect(-1).isEmpty());
    CHECK(item.columnStripRect(4).isEmpty());
    CHECK(item.rowStripRect(6).isEmpty());
    // Neither the table nor anything else of it moved.
    CHECK(item.titleTextRect() == QRectF(0.0, top, cw, title));
    CHECK(item.frameRect() == idleFrame);
    CHECK(item.boundingRect() == idleBounds);

    item.setActive(true);
    // The row of the name spans the frame, handle included.
    CHECK(item.titleRect() == QRectF(left, top, item.frameRect().width(), title));
    CHECK(item.frameRect().right() == Approx(cw + gap + chrome.columnHandleWidth));
    CHECK(item.frameRect().bottom() == Approx(ch + gap + chrome.rowHandleHeight));
    // The move handle sits at the left of the name, on the frame's left edge;
    // the add handles are clear of the table, at the middle of its edges.
    CHECK(item.moveHandleRect().left() == Approx(left));
    CHECK(item.moveHandleRect().center().y() == Approx(top + title / 2.0));
    CHECK(item.addColumnHandleRect().left() == Approx(cw + gap));
    CHECK(item.addColumnHandleRect().center().y() == Approx(ch / 2.0));
    CHECK(item.addRowHandleRect().top() == Approx(ch + gap));
    CHECK(item.addRowHandleRect().center().x() == Approx(cw / 2.0));
    CHECK(item.addCornerHandleRect().center() == item.frameRect().bottomRight());
    // The handles grow the bounds, and lie inside them.
    CHECK(item.boundingRect().width() > idleBounds.width());
    CHECK(item.boundingRect().height() > idleBounds.height());
    CHECK(item.boundingRect().contains(item.moveHandleRect().united(item.addCornerHandleRect())));
    CHECK(item.boundingRect().contains(item.addColumnHandleRect()));
    CHECK(item.boundingRect().contains(item.addRowHandleRect()));
    CHECK(item.boundingRect().contains(item.titleRect()));
    CHECK(item.boundingRect().contains(item.cellAreaRect()));

    // A table without a title has no row for it: everything above the tabs
    // closes, and the handle stays in reach.
    f.table().options.showTitle = false;
    item.syncGeometry();
    CHECK(item.titleRect().isEmpty());
    CHECK(item.titleTextRect().isEmpty());
    CHECK(item.frameRect().top() == Approx(-(gap + axisHeight)));
    CHECK(item.titleTextRect().isEmpty());
    CHECK(item.moveHandleRect().left() == Approx(left));
    CHECK(item.moveHandleRect().top() >= item.frameRect().top());
    f.table().options.showTitle = true;
    item.syncGeometry();
    CHECK(item.titleRect().height() == Approx(title));
}

TEST_CASE("Hit testing maps every zone of an active, hovered table", "[ui][tableitem]")
{
    Fixture f(6, 4);
    TableGraphicsItem item(f.model, f.table());
    item.setActive(true);
    item.setHovered(true);
    item.syncGeometry();
    const double cw = item.contentWidth();
    const double ch = item.contentHeight();

    auto hitAt = [&item](double x, double y) { return item.hitTest(QPointF(x, y)); };

    auto hit = hitAt(50.0, 40.0);
    CHECK(hit.zone == TableGraphicsItem::Zone::Cell);
    CHECK(hit.isCell());
    CHECK(hit.row == 1);
    CHECK(hit.col == 0);
    CHECK(hit.control == TableGraphicsItem::Control::None);

    hit = hitAt(150.0, -17.0); // the tab of column B
    CHECK(hit.zone == TableGraphicsItem::Zone::ColumnAxis);
    CHECK(hit.col == 1);
    hit = hitAt(-20.0, -17.0); // the free corner of the column band, over the row tabs
    CHECK(hit.zone == TableGraphicsItem::Zone::ColumnAxis);
    CHECK(hit.col == -1);
    hit = hitAt(-20.0, 40.0); // the tab of row 1
    CHECK(hit.zone == TableGraphicsItem::Zone::RowAxis);
    CHECK(hit.row == 1);

    hit = hitAt(111.0, -17.0); // near the boundary right of column A
    CHECK(hit.zone == TableGraphicsItem::Zone::ColumnDivider);
    CHECK(hit.col == 0);
    hit = hitAt(150.0, -17.0); // far from any boundary
    CHECK(hit.zone == TableGraphicsItem::Zone::ColumnAxis);
    hit = hitAt(-20.0, 28.5); // near the boundary below the header row
    CHECK(hit.zone == TableGraphicsItem::Zone::RowDivider);
    CHECK(hit.row == 0);
    hit = hitAt(-20.0, 13.0);
    CHECK(hit.zone == TableGraphicsItem::Zone::RowAxis);
    CHECK(hit.row == 0);

    hit = hitAt(60.0, -45.0); // the row of the name
    CHECK(hit.zone == TableGraphicsItem::Zone::Title);
    hit = hitAt(item.moveHandleRect().center().x(), item.moveHandleRect().center().y());
    CHECK(hit.zone == TableGraphicsItem::Zone::MoveHandle);
    hit = hitAt(cw + 5.0, ch / 2.0);
    CHECK(hit.zone == TableGraphicsItem::Zone::AddColumnHandle);
    hit = hitAt(cw / 2.0, ch + 5.0);
    CHECK(hit.zone == TableGraphicsItem::Zone::AddRowHandle);
    hit = hitAt(item.addCornerHandleRect().center().x(), item.addCornerHandleRect().center().y());
    CHECK(hit.zone == TableGraphicsItem::Zone::AddCornerHandle);

    // The gaps around the table belong to the table: dragging there moves it.
    hit = hitAt(cw + 3.0, 10.0); // the gap right of the table, outside the handle
    CHECK(hit.zone == TableGraphicsItem::Zone::Frame);
    hit = hitAt(-3.0, -3.0);
    CHECK(hit.zone == TableGraphicsItem::Zone::Frame);
    hit = hitAt(-70.0, -70.0); // outside the item entirely
    CHECK(hit.zone == TableGraphicsItem::Zone::None);
}

// The tabs follow the pointer, not the active state (doc 01 section 4.2):
// they come with a hover and go with it, and are live all the while.
TEST_CASE("The tabs come with the pointer, active table or not", "[ui][tableitem]")
{
    Fixture f(6, 4);
    TableGraphicsItem item(f.model, f.table());
    item.syncGeometry();
    const QPointF columnTab(150.0, -17.0);
    const QPointF rowTab(-20.0, 40.0);

    // Idle: the band of the tabs is the table's, but holds no control.
    CHECK_FALSE(item.showsTabs());
    CHECK(item.isHovered() == false);
    CHECK(item.columnStripRect(1).isEmpty());
    CHECK(item.rowStripRect(1).isEmpty());
    CHECK(item.hitTest(columnTab).zone == TableGraphicsItem::Zone::Frame);
    CHECK(item.hitTest(rowTab).zone == TableGraphicsItem::Zone::Frame);

    item.setHovered(true);
    CHECK(item.isHovered());
    CHECK(item.showsTabs());
    auto hit = item.hitTest(columnTab);
    CHECK(hit.zone == TableGraphicsItem::Zone::ColumnAxis);
    CHECK(hit.col == 1);
    hit = item.hitTest(rowTab);
    CHECK(hit.zone == TableGraphicsItem::Zone::RowAxis);
    CHECK(hit.row == 1);
    hit = item.hitTest(QPointF(111.0, -17.0));
    CHECK(hit.zone == TableGraphicsItem::Zone::ColumnDivider);
    // What is not a control stays the table's: no handle row while inactive.
    CHECK(item.hitTest(QPointF(60.0, -45.0)).zone == TableGraphicsItem::Zone::Frame);
    // Where the add handle of an active table lies is past the idle frame.
    const QRectF handleSpot = item.addColumnHandleRect();
    item.setActive(true);
    const QRectF handle = item.addColumnHandleRect();
    item.setActive(false);
    CHECK(handleSpot.isEmpty());
    CHECK_FALSE(handle.isEmpty());
    CHECK(item.hitTest(handle.center()).zone == TableGraphicsItem::Zone::None);

    // The active state adds the handles; the tabs are the pointer's business.
    item.setActive(true);
    CHECK(item.showsTabs());
    item.setHovered(false);
    CHECK(item.isActive());
    CHECK_FALSE(item.showsTabs());
    CHECK(item.columnAxisRect().isEmpty());
    CHECK(item.rowAxisRect().isEmpty());
    CHECK(item.hitTest(columnTab).zone == TableGraphicsItem::Zone::Frame);
    CHECK(item.hitTest(QPointF(60.0, -45.0)).zone == TableGraphicsItem::Zone::Title);
    item.setActive(false);
    item.setHovered(false);
    CHECK(item.columnStripRect(1).isEmpty());
    CHECK(item.boundingRect() == item.frameRect());
}

TEST_CASE("An idle table answers with its cells and its frame only", "[ui][tableitem]")
{
    Fixture f(6, 4);
    TableGraphicsItem item(f.model, f.table());
    item.syncGeometry();
    const double cw = item.contentWidth();
    const double ch = item.contentHeight();

    auto checkNoChrome = [&](const QPointF& point) {
        const auto hit = item.hitTest(point);
        CHECK(hit.zone != TableGraphicsItem::Zone::Title);
        CHECK(hit.zone != TableGraphicsItem::Zone::ColumnAxis);
        CHECK(hit.zone != TableGraphicsItem::Zone::RowAxis);
        CHECK(hit.zone != TableGraphicsItem::Zone::ColumnDivider);
        CHECK(hit.zone != TableGraphicsItem::Zone::RowDivider);
        CHECK(hit.zone != TableGraphicsItem::Zone::MoveHandle);
        CHECK(hit.zone != TableGraphicsItem::Zone::AddColumnHandle);
        CHECK(hit.zone != TableGraphicsItem::Zone::AddRowHandle);
        CHECK(hit.zone != TableGraphicsItem::Zone::AddCornerHandle);
        return hit;
    };

    const auto outside = checkNoChrome(QPointF(60.0, -75.0)); // clear above the row of the name
    CHECK(outside.zone == TableGraphicsItem::Zone::None);
    const auto name = checkNoChrome(QPointF(60.0, -45.0)); // the name shows, but is no control
    CHECK(name.zone == TableGraphicsItem::Zone::Frame);
    const auto corner = checkNoChrome(QPointF(-3.0, -3.0));
    CHECK(corner.zone == TableGraphicsItem::Zone::Frame);
    const auto cell = checkNoChrome(QPointF(50.0, 40.0));
    CHECK(cell.zone == TableGraphicsItem::Zone::Cell);
    const auto handleSpot = checkNoChrome(QPointF(cw + 5.0, ch / 2.0)); // where [=] would be
    CHECK(handleSpot.zone == TableGraphicsItem::Zone::Frame);
    const auto far = checkNoChrome(QPointF(cw + 50.0, ch / 2.0));
    CHECK(far.zone == TableGraphicsItem::Zone::None);
}

TEST_CASE("Cell controls answer their hit zone", "[ui][tableitem]")
{
    Fixture f(6, 4);
    const std::int32_t checkboxFormat = f.model.internFormat(core::CellFormat::defaultsFor(core::FormatKind::Checkbox));
    f.model.setCellFormat(f.tableId, f.table().rowIdAt(2), f.table().colIdAt(2), checkboxFormat);

    TableGraphicsItem item(f.model, f.table());
    item.syncGeometry();

    const QRectF rect = item.cellRect(2, 2);
    auto hit = item.hitTest(rect.center());
    CHECK(hit.zone == TableGraphicsItem::Zone::Cell);
    CHECK(hit.row == 2);
    CHECK(hit.col == 2);
    CHECK(hit.control == TableGraphicsItem::Control::Checkbox);

    hit = item.hitTest(QPointF(rect.left() + 2.0, rect.center().y()));
    CHECK(hit.zone == TableGraphicsItem::Zone::Cell);
    CHECK(hit.control == TableGraphicsItem::Control::None);
}

TEST_CASE("Frozen header rows map hits to the pinned header row", "[ui][tableitem]")
{
    Fixture f(6, 4);
    f.table().options.freezeHeaderRows = true;
    TableGraphicsItem item(f.model, f.table());
    item.syncGeometry();

    const QRectF visibleArea(0.0, 100.0, 800.0, 600.0);
    auto hit = item.hitTest(QPointF(50.0, 110.0), visibleArea); // inside the pinned band
    CHECK(hit.zone == TableGraphicsItem::Zone::Cell);
    CHECK(hit.row == 0);
    CHECK(hit.col == 0);

    hit = item.hitTest(QPointF(150.0, 113.0), visibleArea);
    CHECK(hit.row == 0);
    CHECK(hit.col == 1);

    hit = item.hitTest(QPointF(50.0, 130.0), visibleArea); // below the pinned band: natural row
    CHECK(hit.zone == TableGraphicsItem::Zone::Cell);
    CHECK(hit.row == 5);

    // Without a visible area there is no pinning at all.
    hit = item.hitTest(QPointF(50.0, 110.0));
    CHECK(hit.row == 4);

}

// ---- display text -----------------------------------------------------------------

TEST_CASE("displayText formats every value type through its format", "[ui][tableitem]")
{
    Fixture f(6, 4);
    DocumentModel& model = f.model;
    Table& table = f.table();
    const auto text = [&](int row, int col) { return TableGraphicsItem::displayText(model, table, row, col); };

    auto cell = [&](int row, int col) -> Cell& { return model.cellAtPos(f.tableId, row, col); };

    cell(1, 0).value = CellValue::number(1234.5);
    CHECK(text(1, 0) == "1234.5");

    cell(1, 1).value = CellValue::number(1234567.0);
    model.setCellFormat(f.tableId, table.rowIdAt(1), table.colIdAt(1),
        model.internFormat(core::CellFormat::defaultsFor(core::FormatKind::Number)));
    CHECK(text(1, 1) == "1,234,567");

    cell(2, 0).value = CellValue::number(0.125);
    model.setCellFormat(f.tableId, table.rowIdAt(2), table.colIdAt(0),
        model.internFormat(core::CellFormat::defaultsFor(core::FormatKind::Percent)));
    CHECK(text(2, 0) == "12.5%");

    cell(2, 1).value = CellValue::number(99.0);
    {
        core::CellFormat currency = core::CellFormat::defaultsFor(core::FormatKind::Currency);
        currency.options.currencyCode = "USD";
        model.setCellFormat(f.tableId, table.rowIdAt(2), table.colIdAt(1), model.internFormat(currency));
    }
    CHECK(text(2, 1) == "$99.00");

    cell(3, 0).value = CellValue::dateTime(1709251200000); // 2024-03-01 UTC
    CHECK(text(3, 0) == "2024-03-01");

    cell(3, 1).value = CellValue::error(core::ErrorCode::DivByZero);
    CHECK(text(3, 1) == "#DIV/0!");

    cell(4, 0).value = CellValue::boolean(true);
    CHECK(text(4, 0) == "true");

    cell(4, 1).value = CellValue::text("00123");
    model.setCellFormat(f.tableId, table.rowIdAt(4), table.colIdAt(1),
        model.internFormat(core::CellFormat::defaultsFor(core::FormatKind::Text)));
    CHECK(text(4, 1) == "00123");

    CHECK(text(0, 0).isEmpty()); // an untouched cell
    CHECK(text(5, 3).isEmpty());
    CHECK(text(-1, 0).isEmpty()); // out of range is blank, not a crash
}

// ---- painting ---------------------------------------------------------------------

TEST_CASE("Painting shows bands, alternating rows and the selection frame", "[ui][tableitem]")
{
    Fixture f(6, 4);
    f.model.cellAtPos(f.tableId, 0, 1).value = CellValue::text("Income");
    TableGraphicsItem item(f.model, f.table());
    item.setActive(true);
    item.syncGeometry();

    const QColor headerFill = themeColour(f.table().options.theme.headerFill, QColor("#2F3E53"));
    const QColor alternatingFill = themeColour(f.table().options.theme.alternatingFill, QColor("#F3F5F8"));

    Rendered painted = render(item);
    CHECK(colourClose(painted.pixel(200.0, 12.0), headerFill, 2)); // header row, right of the label
    CHECK(colourClose(painted.pixel(300.0, 90.0), QColor(Qt::white), 2)); // body row 3 (not banded)
    CHECK(colourClose(painted.pixel(300.0, 65.0), alternatingFill, 2)); // body row 2 (banded)

    // The selection frame follows rangeRect.
    item.setSelection(CellRange::cell(1, 1));
    painted = render(item);
    const QRectF selected = item.rangeRect(CellRange::cell(1, 1));
    CHECK(painted.hasPixelNear(selected.adjusted(-3.0, -3.0, 3.0, 3.0), theme().selectionStroke, 60));

    // Unsetting the selection removes the frame again.
    item.setSelection(std::nullopt);
    painted = render(item);
    CHECK_FALSE(painted.hasPixelNear(selected.adjusted(-3.0, -3.0, 3.0, 3.0), theme().selectionStroke, 60));

    // Reference highlights draw their own colour over their range.
    ReferenceHighlight highlight;
    highlight.tableId = f.tableId;
    highlight.range = CellRange{1, 1, 2, 1};
    highlight.color = QColor("#22A06B");
    highlight.slot = 0;
    item.setReferenceHighlights({highlight});
    painted = render(item);
    const QRectF referenced = item.rangeRect(highlight.range);
    CHECK(painted.hasPixelNear(referenced.adjusted(-3.0, -3.0, 3.0, 3.0), highlight.color, 60));
}

TEST_CASE("A hidden row leaves no gap and a merged block hides its grid lines", "[ui][tableitem]")
{
    Fixture f(6, 4);
    DocumentModel& model = f.model;
    TableGraphicsItem item(model, f.table());
    item.syncGeometry();

    model.setRowHidden(f.tableId, 1, true);
    item.syncGeometry();
    Rendered painted = render(item);
    // Row 2 now begins right where row 1 would have been: banded fill, no gap.
    const QColor alternatingFill = themeColour(f.table().options.theme.alternatingFill, QColor("#F3F5F8"));
    CHECK(colourClose(painted.pixel(300.0, 30.0), alternatingFill, 2));
    CHECK_FALSE(colourClose(painted.pixel(300.0, 30.0), QColor(Qt::white), 0));

    model.setRowHidden(f.tableId, 1, false);
    REQUIRE(model.mergeCells(f.tableId, 1, 1, 2, 2));
    core::CellStyle white;
    white.bgColor = "#FFFFFF";
    model.setCellStyle(f.tableId, f.table().rowIdAt(1), f.table().colIdAt(1), model.internStyle(white));
    item.syncGeometry();

    painted = render(item);
    const QColor gridline = themeColour(f.table().options.theme.gridlineColor, QColor("#E6E9EF"));
    // Inside the block: neither the horizontal nor the vertical inner line.
    CHECK(colourClose(painted.pixel(162.0, 52.0), QColor(Qt::white), 4));
    CHECK(colourClose(painted.pixel(215.0, 39.0), QColor(Qt::white), 4));
    // Outside the block the same boundaries are ordinary gridlines.
    CHECK(colourClose(painted.pixel(50.0, 51.0), gridline, 2));
    CHECK(colourClose(painted.pixel(323.0, 39.0), gridline, 2));
}

TEST_CASE("The name always paints, the tabs only while hovered, and the table casts no shadow", "[ui][tableitem]")
{
    Fixture f(6, 4);
    TableGraphicsItem item(f.model, f.table());
    item.syncGeometry();
    const QRectF area = item.cellAreaRect();
    const QColor canvas = theme().canvasBackground;

    // Idle: the name shows above the band of the tabs, and the band is bare canvas.
    Rendered painted = render(item);
    CHECK(painted.hasDarkPixel(item.titleTextRect()));
    CHECK(colourClose(painted.pixel(150.0, -17.0), canvas, 0));
    CHECK(colourClose(painted.pixel(-27.0, 40.0), canvas, 0));

    // Hovered: the tabs are there, a little apart from the table.
    item.setHovered(true);
    painted = render(item);
    const QRectF columnTab = item.columnStripRect(1);
    const QRectF rowTab = item.rowStripRect(1);
    REQUIRE_FALSE(columnTab.isEmpty());
    REQUIRE_FALSE(rowTab.isEmpty());
    CHECK(colourClose(painted.pixel(columnTab.left() + 6.0, columnTab.top() + 3.0), theme().tabFill, 2));
    CHECK(colourClose(painted.pixel(rowTab.left() + 6.0, rowTab.top() + 3.0), theme().tabFill, 2));
    CHECK(painted.hasDarkPixel(columnTab)); // the letter of the column
    CHECK(painted.hasDarkPixel(rowTab)); // the number of the row
    CHECK(painted.hasDarkPixel(item.rowStripRect(0))); // the header row is numbered 0
    // The gap between the tabs and the table stays canvas.
    CHECK(colourClose(painted.pixel(150.0, -2.5), canvas, 0));
    CHECK(colourClose(painted.pixel(-2.5, 40.0), canvas, 0));

    // No card and no shadow: right outside the table's border there is canvas.
    item.setHovered(false);
    painted = render(item);
    CHECK(colourClose(painted.pixel(area.right() + 2.0, area.center().y()), canvas, 0));
    CHECK(colourClose(painted.pixel(area.center().x(), area.bottom() + 2.0), canvas, 0));
    CHECK(colourClose(painted.pixel(area.left() - 2.0, area.center().y()), canvas, 0));
    CHECK(colourClose(painted.pixel(area.center().x(), -2.0), canvas, 0));
    CHECK(colourClose(painted.pixel(area.right() + 2.0, area.bottom() + 2.0), canvas, 0));

    // The handles belong to the active table alone.
    item.setActive(true);
    const QRectF handle = item.addColumnHandleRect();
    const QRectF move = item.moveHandleRect();
    painted = render(item);
    CHECK(painted.hasDarkPixel(handle));
    CHECK(painted.hasDarkPixel(move));
    item.setActive(false);
    painted = render(item);
    CHECK_FALSE(painted.hasDarkPixel(handle));
    CHECK_FALSE(painted.hasDarkPixel(move));
    CHECK(painted.hasDarkPixel(item.titleTextRect()));
}

TEST_CASE("Frozen header rows repaint pinned at the viewport edge", "[ui][tableitem]")
{
    Fixture f(8, 4);
    f.table().options.freezeHeaderRows = true;
    TableGraphicsItem item(f.model, f.table());
    item.setActive(true);
    item.syncGeometry();

    const QColor headerFill = themeColour(f.table().options.theme.headerFill, QColor("#2F3E53"));
    const QRectF exposed(0.0, 100.0, 800.0, 600.0); // scrolled 100 px into the table
    const Rendered painted = renderItem(item, exposed);

    CHECK(colourClose(painted.pixel(300.0, 112.0), headerFill, 2)); // the pinned band
    const QColor alternatingFill = themeColour(f.table().options.theme.alternatingFill, QColor("#F3F5F8"));
    CHECK(colourClose(painted.pixel(300.0, 160.0), alternatingFill, 2)); // banded body row below it
    CHECK(colourClose(painted.pixel(300.0, 190.0), QColor(Qt::white), 2)); // plain body row
}

TEST_CASE("Painting a 20000x60 table viewport is culled and fast", "[ui][tableitem][perf]")
{
    Fixture f(20000, 60);
    TableGraphicsItem item(f.model, f.table());
    item.syncGeometry();
    CHECK(item.contentHeight() == Approx(20000.0 * 26.0).epsilon(0.0001));

    QElapsedTimer timer;
    timer.start();
    const QRectF exposed(0.0, 0.0, 800.0, 600.0);
    const Rendered painted = renderItem(item, exposed);
    const double elapsed = static_cast<double>(timer.elapsed());
    INFO("painting 20000x60 rows at 800x600 took " << elapsed << " ms");
    CHECK(elapsed < 1000.0); // generous bound; the viewport only holds ~250 cells
    CHECK(painted.image.size().width() == 802);
}

// ---- query tables -------------------------------------------------------------------

TEST_CASE("Query tables paint their result and an error message", "[ui][tableitem]")
{
    Fixture f(2, 2);
    auto& queryRef = f.model.addObject(std::make_unique<QueryTable>(core::kInvalidId, f.sheetId, std::string("Q")));
    QueryTable* query = &queryRef;
    REQUIRE(query != nullptr);

    QueryResult result;
    result.columns = {"Name", "Amount"};
    result.rows = {{CellValue::text("alice"), CellValue::number(12.5)}};
    f.model.setQueryResult(query->id(), std::move(result));

    TableGraphicsItem item(f.model, *query);
    item.syncGeometry();
    CHECK(item.queryTable() != nullptr);
    CHECK(item.table() == nullptr);
    CHECK(item.grid().rowCount() == 2); // one header row plus one data row
    CHECK(item.contentHeight() == Approx(2 * 26.0));
    CHECK(TableGraphicsItem::displayText(f.model, *query, 0, 0) == "Name");
    CHECK(TableGraphicsItem::displayText(f.model, *query, 1, 0) == "alice");
    CHECK(TableGraphicsItem::displayText(f.model, *query, 1, 1) == "12.5");

    item.setActive(true);
    Rendered painted = render(item);
    const QColor headerFill = themeColour(query->theme().headerFill, QColor("#2F3E53"));
    CHECK(colourClose(painted.pixel(200.0, 12.0), headerFill, 2)); // the header band
    CHECK(painted.hasPixelNear(item.titleRect(), theme().sqlBadge, 40)); // the SQL badge

    // A failed run leaves its message on the table (the stale result stays
    // visible in this direct-model edit; the SQL engine would clear it).
    query->lastError = "no such table: broken";
    item.syncGeometry();
    painted = render(item);
    const QRectF bodyRow(0.0, item.rowTop(1), item.contentWidth(), item.rowHeight(1));
    CHECK(painted.hasPixelNear(bodyRow, theme().errorText, 90));
}

