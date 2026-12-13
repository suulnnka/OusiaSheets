// Geometry, hit testing and painting of the table and query table items
// (doc 02 section 3.2): one QGraphicsObject per table, painted in passes with
// viewport culling over the prefix-sum axis metrics.
#include "ui/TableGraphicsItem.h"

#include "core/json/Json.h"
#include "core/layout/MergedRangeIndex.h"
#include "core/layout/TableAxisMetrics.h"
#include "core/model/Cell.h"
#include "core/model/Document.h"
#include "core/model/QueryTable.h"
#include "core/model/Style.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"
#include "core/util/ColumnLabel.h"
#include "core/util/Text.h"
#include "core/value/ValueFormatter.h"
#include "ui/Theme.h"

#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QStyleOptionGraphicsItem>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ousia::ui {

namespace {

// Chrome{}.titleHeight; syncGeometry() restores it when a table shows its
// title again after hiding it.
constexpr double kDefaultTitleHeight = 30.0;

QColor blended(const QColor& base, const QColor& over, double overWeight)
{
    const double keep = 1.0 - overWeight;
    return QColor(static_cast<int>(std::lround(base.red() * keep + over.red() * overWeight)),
        static_cast<int>(std::lround(base.green() * keep + over.green() * overWeight)),
        static_cast<int>(std::lround(base.blue() * keep + over.blue() * overWeight)),
        static_cast<int>(std::lround(base.alpha() * keep + over.alpha() * overWeight)));
}

// ---- cell control geometry (shared by hitTest and paint) --------------------

constexpr double kCheckboxSize = 16.0;
constexpr int kStarCount = 5;
constexpr double kStarSize = 12.0;
constexpr double kStarGap = 2.0;
constexpr double kStepperButtonsWidth = 16.0;
constexpr double kSliderTrackHeight = 4.0;
constexpr double kSliderKnobRadius = 6.0;

QRectF checkboxRect(const QRectF& cell)
{
    return QRectF(cell.left() + (cell.width() - kCheckboxSize) / 2.0, cell.top() + (cell.height() - kCheckboxSize) / 2.0,
        kCheckboxSize, kCheckboxSize);
}

QRectF starsRect(const QRectF& cell)
{
    const double width = kStarCount * kStarSize + (kStarCount - 1) * kStarGap;
    return QRectF(cell.left() + (cell.width() - width) / 2.0, cell.top() + (cell.height() - kStarSize) / 2.0, width,
        kStarSize);
}

QRectF stepperButtonsRect(const QRectF& cell)
{
    const double height = std::min(cell.height() - 6.0, 24.0);
    return QRectF(cell.right() - 4.0 - kStepperButtonsWidth, cell.top() + (cell.height() - height) / 2.0,
        kStepperButtonsWidth, height);
}

QRectF sliderTrackRect(const QRectF& cell)
{
    return QRectF(cell.left() + 8.0, cell.top() + (cell.height() - kSliderTrackHeight) / 2.0,
        std::max(4.0, cell.width() - 16.0), kSliderTrackHeight);
}

QPolygonF starPolygon(const QPointF& center, double radius)
{
    QPolygonF polygon;
    polygon.reserve(10);
    const double inner = radius * 0.45;
    for (int i = 0; i < 10; ++i) {
        const double angle = (-90.0 + i * 36.0) * M_PI / 180.0;
        const double r = i % 2 == 0 ? radius : inner;
        polygon.append(QPointF(center.x() + r * std::cos(angle), center.y() + r * std::sin(angle)));
    }
    return polygon;
}

// A closed path from a polygon's outline (for filled strokes).
QPainterPath pathOf(const QPolygonF& polygon)
{
    QPainterPath path;
    path.addPolygon(polygon);
    path.closeSubpath();
    return path;
}

// Parameters of a cell control: the format's options, overridden by the cell's
// controlJson when it parses as an object carrying the keys.
struct ControlParams {
    double min = 0.0;
    double max = 100.0;
    double step = 1.0;
    std::vector<std::string> options;
};

ControlParams controlParams(const core::CellFormat& format, const std::string& controlJson)
{
    ControlParams params;
    params.min = format.options.min;
    params.max = format.options.max;
    params.step = format.options.step;
    params.options = format.options.popupOptions;
    if (const auto parsed = core::Json::parse(controlJson); parsed && parsed->isObject()) {
        params.min = (*parsed)["min"].toDouble(params.min);
        params.max = (*parsed)["max"].toDouble(params.max);
        params.step = (*parsed)["step"].toDouble(params.step);
        if (const core::Json* options = (*parsed).find("options"); options != nullptr && options->isArray()) {
            params.options = core::Json::toStrings(*options);
        }
    }
    return params;
}

// ---- conditional highlighting rules -----------------------------------------

// One rule of Table::conditionalRulesJson (see the comment above
// storage::SqliteDocumentRepository). js_expr rules are not evaluated here:
// the canvas never runs user JavaScript while painting.
struct ConditionalRule {
    std::vector<core::EntityId> rows;
    std::vector<core::EntityId> cols;
    std::string kind;
    std::string expr;
    std::int32_t styleId = 0;
    bool enabled = true;
};

std::vector<ConditionalRule> parseConditionalRules(const std::string& json)
{
    std::vector<ConditionalRule> rules;
    const auto parsed = core::Json::parse(json);
    if (!parsed || !parsed->isArray()) {
        return rules;
    }
    for (const core::Json& entry : parsed->elements()) {
        if (!entry.isObject()) {
            continue;
        }
        ConditionalRule rule;
        rule.kind = entry["kind"].toString();
        rule.expr = entry["expr"].toString();
        rule.styleId = static_cast<std::int32_t>(entry["styleId"].toInt(0));
        rule.enabled = entry["enabled"].toBool(true);
        const core::Json& scope = entry["scope"];
        if (scope.isObject()) {
            for (const core::Json& id : scope["rows"].elements()) {
                rule.rows.push_back(static_cast<core::EntityId>(id.toInt(0)));
            }
            for (const core::Json& id : scope["cols"].elements()) {
                rule.cols.push_back(static_cast<core::EntityId>(id.toInt(0)));
            }
        }
        rules.push_back(std::move(rule));
    }
    return rules;
}

bool ruleInScope(const ConditionalRule& rule, const core::Grid& grid, int row, int col)
{
    if (!rule.rows.empty()) {
        const core::EntityId rowId = grid.rowIdAt(row);
        if (std::find(rule.rows.begin(), rule.rows.end(), rowId) == rule.rows.end()) {
            return false;
        }
    }
    if (!rule.cols.empty()) {
        const core::EntityId colId = grid.colIdAt(col);
        if (std::find(rule.cols.begin(), rule.cols.end(), colId) == rule.cols.end()) {
            return false;
        }
    }
    return true;
}

// Whether the cell (row, col) satisfies a rule's condition. Numbers compare
// numerically, everything else as (case-insensitive) text.
bool ruleMatches(const ConditionalRule& rule, const core::Grid& grid, int row, int col)
{
    if (!rule.enabled || rule.kind == "js_expr") {
        return false; // js_expr rules are ignored on the canvas
    }
    const core::CellValue& value = grid.valueAt(row, col);
    if (value.isEmpty()) {
        return false;
    }
    const std::string text = value.type() == core::CellValueType::String || value.type() == core::CellValueType::Json
        ? value.text()
        : value.toPlainString();

    if (rule.kind == "contains") {
        if (rule.expr.empty()) {
            return true;
        }
        return core::toLowerAscii(text).find(core::toLowerAscii(rule.expr)) != std::string::npos;
    }
    if (rule.kind == "between") {
        const auto value_number = value.numeric();
        if (!value_number) {
            return false;
        }
        const auto comma = rule.expr.find(',');
        if (comma == std::string::npos) {
            return false;
        }
        const auto low = core::parseNumber(core::trim(rule.expr.substr(0, comma)));
        const auto high = core::parseNumber(core::trim(rule.expr.substr(comma + 1)));
        return low && high && *low <= *value_number && *value_number <= *high;
    }

    const auto value_number = value.numeric();
    const auto expr_number = core::parseNumber(core::trim(rule.expr));
    if (value_number && expr_number) {
        if (rule.kind == "gt") return *value_number > *expr_number;
        if (rule.kind == "lt") return *value_number < *expr_number;
        if (rule.kind == "eq") return *value_number == *expr_number;
        if (rule.kind == "ne") return *value_number != *expr_number;
        return false;
    }
    // Text comparison fallback for gt/lt/eq/ne.
    if (rule.kind == "eq") return core::iequalsAscii(text, rule.expr);
    if (rule.kind == "ne") return !core::iequalsAscii(text, rule.expr);
    if (rule.kind == "gt") return core::toLowerAscii(text) > core::toLowerAscii(rule.expr);
    if (rule.kind == "lt") return core::toLowerAscii(text) < core::toLowerAscii(rule.expr);
    return false;
}

// Merges *overlay* onto *target*: only the fields the overlay actually sets
// take effect (CellStyle defaults mean "inherit").
void overlayStyle(core::CellStyle& target, const core::CellStyle& overlay)
{
    if (!overlay.fontFamily.empty()) target.fontFamily = overlay.fontFamily;
    if (overlay.fontSize > 0.0) target.fontSize = overlay.fontSize;
    if (overlay.bold) target.bold = true;
    if (overlay.italic) target.italic = true;
    if (overlay.underline) target.underline = true;
    if (overlay.strike) target.strike = true;
    if (!overlay.textColor.empty()) target.textColor = overlay.textColor;
    if (!overlay.bgColor.empty()) target.bgColor = overlay.bgColor;
    if (overlay.hAlign != core::HAlign::Auto) target.hAlign = overlay.hAlign;
    if (overlay.vAlign != core::VAlign::Middle) target.vAlign = overlay.vAlign;
    if (overlay.wrapText) target.wrapText = true;
    if (overlay.top.isVisible()) target.top = overlay.top;
    if (overlay.right.isVisible()) target.right = overlay.right;
    if (overlay.bottom.isVisible()) target.bottom = overlay.bottom;
    if (overlay.left.isVisible()) target.left = overlay.left;
}

} // namespace

// ---- Metrics -----------------------------------------------------------------

// Prefix-sum axis metrics of the grid plus the merged-range index; rebuilt by
// syncGeometry() whenever the structure changed.
class TableGraphicsItem::Metrics {
public:
    void rebuild(const core::Grid& grid, const core::Table* table)
    {
        if (table != nullptr) {
            std::vector<core::AxisEntry> rowEntries;
            rowEntries.reserve(table->rows.size());
            for (const auto& row : table->rows) {
                rowEntries.push_back(core::AxisEntry{row.id, row.height, row.hidden});
            }
            rows.build(std::move(rowEntries));

            std::vector<core::AxisEntry> colEntries;
            colEntries.reserve(table->cols.size());
            for (const auto& column : table->cols) {
                colEntries.push_back(core::AxisEntry{column.id, column.width, column.hidden});
            }
            cols.build(std::move(colEntries));

            merged.rebuild(*table);
            hasMerged = !merged.empty();
            return;
        }
        const auto* query = dynamic_cast<const core::QueryTable*>(&grid);
        if (query != nullptr) {
            rows.buildUniform(query->rowCount(), query->defaultRowHeight);
            std::vector<core::AxisEntry> colEntries;
            colEntries.reserve(static_cast<std::size_t>(query->colCount()));
            for (int c = 0; c < query->colCount(); ++c) {
                colEntries.push_back(core::AxisEntry{query->colIdAt(c), query->columnWidth(c), query->isColHidden(c)});
            }
            cols.build(std::move(colEntries));
        } else {
            // A plain Grid implementation without its own sizes.
            rows.buildUniform(grid.rowCount(), 26.0);
            cols.buildUniform(grid.colCount(), 108.0);
        }
        hasMerged = false;
    }

    core::TableAxisMetrics rows;
    core::TableAxisMetrics cols;
    core::MergedRangeIndex merged;
    bool hasMerged = false;
};

// ---- construction / state ------------------------------------------------------

TableGraphicsItem::TableGraphicsItem(const core::DocumentModel& document, core::Grid& grid, QGraphicsItem* parent)
    : QGraphicsObject(parent)
    , document_(document)
    , grid_(grid)
    , metrics_(std::make_unique<Metrics>())
{
    syncGeometry();
}

TableGraphicsItem::~TableGraphicsItem() = default;

const core::DocumentModel& TableGraphicsItem::document() const
{
    return document_;
}

core::Grid& TableGraphicsItem::grid() const
{
    return grid_;
}

core::Table* TableGraphicsItem::table() const
{
    return dynamic_cast<core::Table*>(&grid_);
}

core::QueryTable* TableGraphicsItem::queryTable() const
{
    return dynamic_cast<core::QueryTable*>(&grid_);
}

void TableGraphicsItem::syncGeometry()
{
    const QRectF oldBounds = boundingRect();
    prepareGeometryChange();
    metrics_->rebuild(grid_, table());

    // titleHeight follows the model: 0 while the table shows no title.
    const core::Table* table = this->table();
    const core::QueryTable* query = this->queryTable();
    const bool showsTitle = table != nullptr ? table->options.showTitle
        : query != nullptr                    ? query->showTitle
                                              : true;
    if (!showsTitle) {
        chrome_.titleHeight = 0.0;
    } else if (chrome_.titleHeight <= 0.0) {
        chrome_.titleHeight = kDefaultTitleHeight;
    }

    if (boundingRect() != oldBounds) {
        emit geometryChanged();
    }
    update();
}

void TableGraphicsItem::setActive(bool active)
{
    if (active_ == active) {
        return;
    }
    prepareGeometryChange();
    active_ = active;
    update();
}

bool TableGraphicsItem::isActive() const
{
    return active_;
}

void TableGraphicsItem::setSelection(std::optional<CellRange> selection)
{
    selection_ = std::move(selection);
    update();
}

void TableGraphicsItem::setReferenceHighlights(const std::vector<ReferenceHighlight>& highlights)
{
    highlights_ = highlights;
    update();
}

void TableGraphicsItem::setPendingCells(const std::vector<CellRange>& pending)
{
    pending_ = pending;
    update();
}

// ---- geometry -------------------------------------------------------------------

const TableGraphicsItem::Chrome& TableGraphicsItem::chrome() const
{
    return chrome_;
}

double TableGraphicsItem::rowTop(int row) const
{
    if (row <= 0) {
        return 0.0;
    }
    if (row >= metrics_->rows.count()) {
        return metrics_->rows.total();
    }
    return metrics_->rows.start(row);
}

double TableGraphicsItem::rowHeight(int row) const
{
    if (row < 0 || row >= metrics_->rows.count()) {
        return -1.0;
    }
    return metrics_->rows.isHidden(row) ? 0.0 : metrics_->rows.size(row);
}

double TableGraphicsItem::columnLeft(int col) const
{
    if (col <= 0) {
        return 0.0;
    }
    if (col >= metrics_->cols.count()) {
        return metrics_->cols.total();
    }
    return metrics_->cols.start(col);
}

double TableGraphicsItem::columnWidth(int col) const
{
    if (col < 0 || col >= metrics_->cols.count()) {
        return -1.0;
    }
    return metrics_->cols.isHidden(col) ? 0.0 : metrics_->cols.size(col);
}

bool TableGraphicsItem::isRowVisible(int row) const
{
    return row >= 0 && row < metrics_->rows.count() && !metrics_->rows.isHidden(row);
}

bool TableGraphicsItem::isColumnVisible(int col) const
{
    return col >= 0 && col < metrics_->cols.count() && !metrics_->cols.isHidden(col);
}

double TableGraphicsItem::contentWidth() const
{
    return metrics_->cols.total();
}

double TableGraphicsItem::contentHeight() const
{
    return metrics_->rows.total();
}

QRectF TableGraphicsItem::cellAreaRect() const
{
    return {0.0, 0.0, contentWidth(), contentHeight()};
}

QRectF TableGraphicsItem::cardRect() const
{
    const double p = chrome_.padding;
    if (!active_) {
        // The name sits above the cell area, inside the card, as it does in Numbers.
        return {-p, -(chrome_.titleHeight + p), contentWidth() + 2.0 * p, chrome_.titleHeight + contentHeight() + 2.0 * p};
    }
    const double top = -(chrome_.titleHeight + chrome_.axisHeight);
    return {-chrome_.axisWidth, top, chrome_.axisWidth + contentWidth() + p, -top + contentHeight() + p};
}

QRectF TableGraphicsItem::cellRect(int row, int col) const
{
    if (metrics_->hasMerged) {
        if (const core::MergedBlock* block = metrics_->merged.blockAt(row, col)) {
            const double x1 = metrics_->cols.start(block->col);
            const double x2 = metrics_->cols.end(block->col + block->colSpan - 1);
            const double y1 = metrics_->rows.start(block->row);
            const double y2 = metrics_->rows.end(block->row + block->rowSpan - 1);
            return {x1, y1, x2 - x1, y2 - y1};
        }
    }
    return {metrics_->cols.start(col), metrics_->rows.start(row), columnWidth(col), rowHeight(row)};
}

QRectF TableGraphicsItem::rangeRect(const CellRange& range) const
{
    const int rows = metrics_->rows.count();
    const int cols = metrics_->cols.count();
    if (rows == 0 || cols == 0) {
        return {};
    }
    const int r1 = std::clamp(range.row1, 0, rows - 1);
    const int r2 = std::clamp(range.row2, 0, rows - 1);
    const int c1 = std::clamp(range.col1, 0, cols - 1);
    const int c2 = std::clamp(range.col2, 0, cols - 1);
    const double x1 = metrics_->cols.start(c1);
    const double x2 = metrics_->cols.end(c2);
    const double y1 = metrics_->rows.start(r1);
    const double y2 = metrics_->rows.end(r2);
    return {x1, y1, x2 - x1, y2 - y1};
}

QRectF TableGraphicsItem::titleRect() const
{
    if (!active_ || chrome_.titleHeight <= 0.0) {
        return {};
    }
    return {-chrome_.axisWidth, -(chrome_.titleHeight + chrome_.axisHeight),
        chrome_.axisWidth + contentWidth() + chrome_.padding, chrome_.titleHeight};
}

QRectF TableGraphicsItem::titleTextRect() const
{
    if (chrome_.titleHeight <= 0.0) {
        return {};
    }
    // Above the strips of an active table and right above the cell area the
    // rest of the time; the text starts at the cell area's left edge in both.
    const double top = active_ ? -(chrome_.titleHeight + chrome_.axisHeight) : -(chrome_.titleHeight + chrome_.padding);
    return {0.0, top, contentWidth(), chrome_.titleHeight};
}

QRectF TableGraphicsItem::columnAxisRect() const
{
    if (!active_) {
        return {};
    }
    // The letter strip sits directly above the cell area, below the title row;
    // the piece left of the cell area is the corner box above the row numbers.
    return {-chrome_.axisWidth, -chrome_.axisHeight, chrome_.axisWidth + contentWidth() + chrome_.padding,
        chrome_.axisHeight};
}

QRectF TableGraphicsItem::columnStripRect(int col) const
{
    const QRectF axis = columnAxisRect();
    if (!active_ || col < 0 || col >= grid_.colCount() || !isColumnVisible(col)) {
        return {};
    }
    return {columnLeft(col), axis.top(), columnWidth(col), axis.height()};
}

QRectF TableGraphicsItem::formulaBadgeRect(int col) const
{
    const QRectF strip = columnStripRect(col);
    if (strip.isEmpty() || !grid_.isFormulaColumn(col)) {
        return {};
    }
    // Clear of the right boundary, which is the divider's to hit.
    const double right = strip.right() - std::max(5.0, chrome_.dividerTolerance);
    return {right - chrome_.formulaBadgeWidth, strip.center().y() - chrome_.formulaBadgeHeight / 2.0,
        chrome_.formulaBadgeWidth, chrome_.formulaBadgeHeight};
}

QRectF TableGraphicsItem::rowAxisRect() const
{
    if (!active_) {
        return {};
    }
    return {-chrome_.axisWidth, 0.0, chrome_.axisWidth, contentHeight()};
}

QRectF TableGraphicsItem::moveHandleRect() const
{
    if (!active_) {
        return {};
    }
    const QPointF corner = cardRect().topLeft();
    return {corner.x() - chrome_.handleRadius, corner.y() - chrome_.handleRadius, 2.0 * chrome_.handleRadius,
        2.0 * chrome_.handleRadius};
}

QRectF TableGraphicsItem::addColumnHandleRect() const
{
    if (!active_) {
        return {};
    }
    // Right of the last visible column, vertically centred on the content.
    return {contentWidth(), contentHeight() / 2.0 - chrome_.columnHandleHeight / 2.0, chrome_.columnHandleWidth,
        chrome_.columnHandleHeight};
}

QRectF TableGraphicsItem::addRowHandleRect() const
{
    if (!active_) {
        return {};
    }
    // Below the last visible row, horizontally centred on the content.
    return {contentWidth() / 2.0 - chrome_.rowHandleWidth / 2.0, contentHeight(), chrome_.rowHandleWidth,
        chrome_.rowHandleHeight};
}

QRectF TableGraphicsItem::addCornerHandleRect() const
{
    if (!active_) {
        return {};
    }
    // The outer corner next to both the column and the row handle.
    const QPointF corner = cardRect().bottomRight();
    return {corner.x() - chrome_.cornerHandleRadius, corner.y() - chrome_.cornerHandleRadius,
        2.0 * chrome_.cornerHandleRadius, 2.0 * chrome_.cornerHandleRadius};
}

QRectF TableGraphicsItem::boundingRect() const
{
    QRectF bounds = cardRect();
    if (active_) {
        bounds = bounds.united(moveHandleRect())
                     .united(addColumnHandleRect())
                     .united(addRowHandleRect())
                     .united(addCornerHandleRect());
    }
    const Theme& t = theme();
    bounds.adjust(-t.cardShadowBlur, -t.cardShadowBlur, t.cardShadowBlur + t.cardShadowOffset,
        t.cardShadowBlur + t.cardShadowOffset);
    return bounds;
}

int TableGraphicsItem::rowAt(double y) const
{
    return metrics_->rows.indexAt(y);
}

int TableGraphicsItem::columnAt(double x) const
{
    return metrics_->cols.indexAt(x);
}

std::pair<int, int> TableGraphicsItem::visibleRows(double y1, double y2) const
{
    int first = 0;
    int last = -1;
    metrics_->rows.rangeFor(y1, y2, &first, &last);
    while (first <= last && metrics_->rows.isHidden(first)) {
        ++first;
    }
    while (last >= first && metrics_->rows.isHidden(last)) {
        --last;
    }
    if (first > last) {
        return {1, 0};
    }
    return {first, last};
}

std::pair<int, int> TableGraphicsItem::visibleColumns(double x1, double x2) const
{
    int first = 0;
    int last = -1;
    metrics_->cols.rangeFor(x1, x2, &first, &last);
    while (first <= last && metrics_->cols.isHidden(first)) {
        ++first;
    }
    while (last >= first && metrics_->cols.isHidden(last)) {
        --last;
    }
    if (first > last) {
        return {1, 0};
    }
    return {first, last};
}

// ---- hit testing ------------------------------------------------------------------

TableGraphicsItem::Hit TableGraphicsItem::hitTest(const QPointF& local, const QRectF& visibleArea) const
{
    Hit hit;

    // The control drawn at *point* inside cell (row, col), if any. Kept local
    // so the header stays free of implementation details.
    auto controlAt = [this](int row, int col, const QPointF& point) -> Control {
        if (row < 0 || col < 0 || row >= grid_.rowCount() || col >= grid_.colCount()) {
            return Control::None;
        }
        core::CellFormat format;
        if (const core::CellFormat* found = document_.formats().find(grid_.formatIdAt(row, col))) {
            format = *found;
        }
        const QRectF rect = cellRect(row, col);
        switch (format.kind) {
        case core::FormatKind::Checkbox:
            return checkboxRect(rect).adjusted(-2.0, -2.0, 2.0, 2.0).contains(point) ? Control::Checkbox
                                                                                     : Control::None;
        case core::FormatKind::StarRating:
            return starsRect(rect).adjusted(-2.0, -2.0, 2.0, 2.0).contains(point) ? Control::Stars : Control::None;
        case core::FormatKind::Stepper: {
            const QRectF buttons = stepperButtonsRect(rect);
            if (!buttons.contains(point)) {
                return Control::None;
            }
            return point.y() < buttons.center().y() ? Control::StepperUp : Control::StepperDown;
        }
        case core::FormatKind::Popup:
            return Control::Popup; // the whole cell
        case core::FormatKind::Slider:
            return sliderTrackRect(rect).adjusted(0.0, -5.0, 0.0, 5.0).contains(point) ? Control::Slider
                                                                                       : Control::None;
        default:
            return Control::None;
        }
    };

    // Maps a point inside the pinned frozen header band (header rows at the
    // top edge of *visibleArea*, header columns at its left edge) to the
    // header row/column it shows.
    auto frozenHit = [&](const QPointF& point) -> Hit {
        const core::Table* table = this->table();
        if (table == nullptr || visibleArea.isEmpty()) {
            return {}; // query tables have no freeze options
        }
        if (point.x() < 0.0 || point.x() > contentWidth() || point.y() < 0.0 || point.y() > contentHeight()) {
            return {};
        }
        if (table->options.freezeHeaderRows && grid_.headerRows() > 0 && visibleArea.top() > 0.0) {
            const double offset = point.y() - visibleArea.top();
            const int headerRows = grid_.headerRows();
            for (int r = 0; r < headerRows; ++r) {
                const double height = rowHeight(r);
                if (height <= 0.0) {
                    continue;
                }
                if (offset >= rowTop(r) && offset < rowTop(r) + height) {
                    Hit pinned;
                    pinned.zone = Zone::Cell;
                    pinned.row = r;
                    pinned.col = columnAt(point.x());
                    pinned.control = controlAt(pinned.row, pinned.col, point);
                    return pinned;
                }
            }
        }
        if (table->options.freezeHeaderCols && grid_.headerCols() > 0 && visibleArea.left() > 0.0) {
            const double offset = point.x() - visibleArea.left();
            const int headerCols = grid_.headerCols();
            for (int c = 0; c < headerCols; ++c) {
                const double width = columnWidth(c);
                if (width <= 0.0) {
                    continue;
                }
                if (offset >= columnLeft(c) && offset < columnLeft(c) + width) {
                    Hit pinned;
                    pinned.zone = Zone::Cell;
                    pinned.row = rowAt(point.y());
                    pinned.col = c;
                    pinned.control = controlAt(pinned.row, pinned.col, point);
                    return pinned;
                }
            }
        }
        return {};
    };

    if (active_) {
        // Handles win over everything else.
        if (moveHandleRect().contains(local)) {
            hit.zone = Zone::MoveHandle;
            return hit;
        }
        if (addColumnHandleRect().contains(local)) {
            hit.zone = Zone::AddColumnHandle;
            return hit;
        }
        if (addRowHandleRect().contains(local)) {
            hit.zone = Zone::AddRowHandle;
            return hit;
        }
        if (addCornerHandleRect().contains(local)) {
            hit.zone = Zone::AddCornerHandle;
            return hit;
        }
        if (titleRect().contains(local)) {
            hit.zone = Zone::Title;
            return hit;
        }

        const double tolerance = chrome_.dividerTolerance;
        if (columnAxisRect().contains(local)) {
            if (local.x() >= 0.0) {
                // Not the corner box: look for a divider near a boundary.
                const int index = metrics_->cols.lowerBound(local.x());
                int divider = -1;
                double bestDistance = tolerance;
                if (index > 0) {
                    const int leftCol = metrics_->cols.resizableIndexBefore(index);
                    if (leftCol >= 0) {
                        const double distance = std::fabs(local.x() - metrics_->cols.end(leftCol));
                        if (distance <= bestDistance) {
                            bestDistance = distance;
                            divider = leftCol;
                        }
                    }
                }
                if (index < metrics_->cols.count()) {
                    const double distance = std::fabs(local.x() - metrics_->cols.end(index));
                    if (distance <= bestDistance) {
                        bestDistance = distance;
                        divider = index;
                    }
                }
                if (divider >= 0) {
                    hit.zone = Zone::ColumnDivider;
                    hit.col = divider;
                    return hit;
                }
            }
            hit.col = local.x() >= 0.0 ? columnAt(local.x()) : -1;
            // The fx badge of a formula column opens its formula.
            if (hit.col >= 0 && formulaBadgeRect(hit.col).contains(local)) {
                hit.zone = Zone::FormulaBadge;
                return hit;
            }
            hit.zone = Zone::ColumnAxis;
            return hit;
        }
        if (rowAxisRect().contains(local)) {
            const int index = metrics_->rows.lowerBound(local.y());
            int divider = -1;
            double bestDistance = tolerance;
            if (index > 0) {
                const int upperRow = metrics_->rows.resizableIndexBefore(index);
                if (upperRow >= 0) {
                    const double distance = std::fabs(local.y() - metrics_->rows.end(upperRow));
                    if (distance <= bestDistance) {
                        bestDistance = distance;
                        divider = upperRow;
                    }
                }
            }
            if (index < metrics_->rows.count()) {
                const double distance = std::fabs(local.y() - metrics_->rows.end(index));
                if (distance <= bestDistance) {
                    bestDistance = distance;
                    divider = index;
                }
            }
            if (divider >= 0) {
                hit.zone = Zone::RowDivider;
                hit.row = divider;
                return hit;
            }
            hit.zone = Zone::RowAxis;
            hit.row = rowAt(local.y());
            return hit;
        }
    }

    if (cellAreaRect().contains(local)) {
        // Frozen header bands are pinned inside the visible area and overlay
        // whatever scrolled beneath them.
        if (const Hit pinned = frozenHit(local); pinned.zone != Zone::None) {
            return pinned;
        }
        hit.zone = Zone::Cell;
        hit.row = rowAt(local.y());
        hit.col = columnAt(local.x());
        hit.control = controlAt(hit.row, hit.col, local);
        return hit;
    }

    if (cardRect().contains(local)) {
        hit.zone = Zone::CardMargin;
        return hit;
    }
    return hit;
}

// ---- display text -----------------------------------------------------------------

QString TableGraphicsItem::displayText(const core::DocumentModel& document, const core::Grid& grid, int row, int col)
{
    const core::CellValue& value = grid.valueAt(row, col);
    if (value.isEmpty()) {
        return {};
    }
    core::CellFormat format;
    if (const core::CellFormat* found = document.formats().find(grid.formatIdAt(row, col))) {
        format = *found;
    }
    core::FormatContext context;
    context.defaultCurrency = document.settings().defaultCurrency;
    return QString::fromStdString(core::ValueFormatter::text(value, format, context));
}

// ---- painting ---------------------------------------------------------------------

// The painting engine: one instance per paint() call, walking the passes of
// doc 02 section 3.2. A nested class so it can read the item's privates while
// the header stays free of implementation details.
class TableGraphicsItem::CellPainter {
public:
    CellPainter(QPainter& painter, const TableGraphicsItem& item, QRectF exposed)
        : p_(painter)
        , item_(item)
        , exposed_(exposed)
        , ch_(item.chrome_)
        , doc_(item.document_)
        , grid_(item.grid_)
        , m_(*item.metrics_)
        , table_(item.table())
        , query_(item.queryTable())
    {
        theme_ = table_ != nullptr ? table_->options.theme
            : query_ != nullptr    ? query_->theme()
                                   : core::TableTheme{};
        context_.defaultCurrency = doc_.settings().defaultCurrency;
    }

    void run();

private:
    // -- small lookups -----------------------------------------------------------
    const Theme& appTheme() const { return theme(); }
    int rowCount() const { return grid_.rowCount(); }
    int colCount() const { return grid_.colCount(); }
    int headerRows() const { return grid_.headerRows(); }
    int headerCols() const { return grid_.headerCols(); }
    int footerRows() const { return grid_.footerRows(); }
    double contentWidth() const { return item_.contentWidth(); }
    double contentHeight() const { return item_.contentHeight(); }
    double rowTop(int r) const { return item_.rowTop(r); }
    double rowHeight(int r) const { return item_.rowHeight(r); }
    double colLeft(int c) const { return item_.columnLeft(c); }
    double colWidth(int c) const { return item_.columnWidth(c); }
    QRectF cellRect(int r, int c) const { return item_.cellRect(r, c); }
    const core::MergedBlock* blockAt(int r, int c) const { return m_.hasMerged ? m_.merged.blockAt(r, c) : nullptr; }

    bool freezeRows() const { return table_ != nullptr && table_->options.freezeHeaderRows; }
    bool freezeCols() const { return table_ != nullptr && table_->options.freezeHeaderCols; }
    bool alternating() const
    {
        return table_ != nullptr ? table_->options.alternatingRows
            : query_ != nullptr  ? query_->alternatingRows
                                 : true;
    }
    bool inHeaderBand(int r, int c) const { return r < headerRows() || c < headerCols(); }
    bool isFilteredOut(int r) const
    {
        return table_ != nullptr && r >= 0 && r < rowCount() && table_->rows[static_cast<std::size_t>(r)].filteredOut;
    }
    bool isPending(int r, int c) const
    {
        return std::any_of(item_.pending_.begin(), item_.pending_.end(),
            [r, c](const CellRange& range) { return range.contains(r, c); });
    }
    // Whether a data row of the formula column *c* shows an error: the fx
    // badge then carries a red dot (doc 01 section 4).
    bool columnShowsError(int c) const;

    // -- model lookups -----------------------------------------------------------
    core::CellFormat cellFormat(int r, int c) const;
    core::CellStyle resolvedStyle(int r, int c) const;
    const core::CellStyle* conditionalStyle(int r, int c) const;
    QFont cellFont(const core::CellStyle& style, bool headerBand) const;
    QColor textColorOf(const core::CellStyle& style, const core::CellValue& value, bool headerBand) const;
    Qt::Alignment alignmentOf(const core::CellStyle& style, const core::CellValue& value,
        const core::CellFormat& format) const;

    // -- painting passes ----------------------------------------------------------
    void paintCard();
    void paintChrome();
    void paintTitle();
    void paintBands();
    void paintCellRange(int r1, int r2, int c1, int c2);
    void paintGridLines(int r1, int r2, int c1, int c2);
    void paintBandBorders();
    void paintOneCell(int r, int c);
    void paintCellText(int r, int c, const QRectF& rect, const core::CellStyle& style, const core::CellValue& value,
        const core::CellFormat& format, const core::CellStyle* ruleStyle);
    void paintControl(int r, int c, const QRectF& rect, const core::CellFormat& format);
    void paintMarks(int r, int c, const QRectF& rect, const core::CellValue& value);
    void paintOverlays();
    void paintStripLabels();
    void paintHandles();
    void paintStickyBands();
    void paintQueryError();
    void drawShadowLine(const QLineF& line);
    void drawStripCell(const QRectF& rect, const QString& label);
    // The letter of column *c* in its strip cell, clear of the fx badge, and
    // the badge itself when the column has a formula.
    void drawColumnStripCell(int c);

    QPainter& p_;
    const TableGraphicsItem& item_;
    QRectF exposed_;
    const Chrome& ch_;
    const core::DocumentModel& doc_;
    const core::Grid& grid_;
    const Metrics& m_;
    const core::Table* table_ = nullptr;
    const core::QueryTable* query_ = nullptr;
    core::TableTheme theme_;
    core::FormatContext context_;
    std::vector<ConditionalRule> rules_;
    int rFirst_ = 0;
    int rLast_ = -1;
    int cFirst_ = 0;
    int cLast_ = -1;
};

void TableGraphicsItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* /*widget*/)
{
    painter->save();
    CellPainter(*painter, *this, option->exposedRect).run();
    painter->restore();
}

void TableGraphicsItem::CellPainter::run()
{
    const auto rows = item_.visibleRows(exposed_.top(), exposed_.bottom());
    rFirst_ = rows.first;
    rLast_ = rows.second;
    const auto cols = item_.visibleColumns(exposed_.left(), exposed_.right());
    cFirst_ = cols.first;
    cLast_ = cols.second;
    if (table_ != nullptr) {
        rules_ = parseConditionalRules(table_->conditionalRulesJson);
    }

    paintCard();
    p_.save();
    // Keep every interior pass inside the rounded card, clear of its border.
    QPainterPath cardPath;
    cardPath.addRoundedRect(item_.cardRect().adjusted(1.0, 1.0, -1.0, -1.0), appTheme().cardRadius - 1.0, appTheme().cardRadius - 1.0);
    p_.setClipPath(cardPath);

    if (item_.active_) {
        paintChrome();
    }
    paintTitle();
    paintBands();
    paintCellRange(rFirst_, rLast_, cFirst_, cLast_);
    paintBandBorders();
    if (query_ != nullptr && !query_->lastError.empty()) {
        paintQueryError();
    }
    paintOverlays();
    if (item_.active_) {
        paintHandles();
    }
    paintStickyBands();
    p_.restore();
}

// -- pass 1: card, shadow and chrome --------------------------------------------

void TableGraphicsItem::CellPainter::paintCard()
{
    const Theme& t = appTheme();
    const QRectF card = item_.cardRect();

    // The soft shadow: a few growing, fading rounded rectangles.
    constexpr int kShadowLayers = 4;
    for (int layer = 1; layer <= kShadowLayers; ++layer) {
        const double f = static_cast<double>(layer) / kShadowLayers;
        QColor color = t.cardShadow;
        color.setAlphaF(color.alphaF() * f);
        QPainterPath shadow;
        shadow.addRoundedRect(
            card.adjusted(-t.cardShadowBlur * f, -t.cardShadowBlur * f + t.cardShadowOffset * f, t.cardShadowBlur * f,
                t.cardShadowBlur * f + t.cardShadowOffset * f),
            t.cardRadius + t.cardShadowBlur * f, t.cardRadius + t.cardShadowBlur * f);
        p_.fillPath(shadow, color);
    }

    p_.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath path;
    path.addRoundedRect(card, t.cardRadius, t.cardRadius);
    p_.fillPath(path, t.cardFill);
    p_.setPen(QPen(t.cardBorder, 1.0));
    p_.drawPath(path);
}

void TableGraphicsItem::CellPainter::paintChrome()
{
    const Theme& t = appTheme();
    const QRectF colAxis = item_.columnAxisRect();
    const QRectF rowAxis = item_.rowAxisRect();
    p_.fillRect(colAxis, t.chromeFill);
    p_.fillRect(rowAxis, t.chromeFill);

    // Strip separators and the boundary lines against the cell area.
    p_.setRenderHint(QPainter::Antialiasing, false);
    p_.setPen(QPen(t.chromeBorder, 1.0));
    for (int c = std::max(cFirst_, 0); c <= cLast_; ++c) {
        if (!item_.isColumnVisible(c) || c == colCount() - 1) {
            continue;
        }
        const double x = colLeft(c) + colWidth(c);
        if (x > 0.0 && x < contentWidth()) {
            p_.drawLine(QPointF(x - 0.5, colAxis.top()), QPointF(x - 0.5, colAxis.bottom()));
        }
    }
    for (int r = std::max(rFirst_, 0); r <= rLast_; ++r) {
        if (!item_.isRowVisible(r) || r == rowCount() - 1) {
            continue;
        }
        const double y = rowTop(r) + rowHeight(r);
        if (y > 0.0 && y < contentHeight()) {
            p_.drawLine(QPointF(rowAxis.left(), y - 0.5), QPointF(rowAxis.right(), y - 0.5));
        }
    }
    p_.drawLine(QPointF(colAxis.left(), colAxis.bottom() - 0.5), QPointF(colAxis.right(), colAxis.bottom() - 0.5));
    p_.drawLine(QPointF(rowAxis.right() - 0.5, rowAxis.top()), QPointF(rowAxis.right() - 0.5, rowAxis.bottom()));

    // Column letters and row numbers, 1-based row numbers.
    QFont stripFont = t.sans(t.chromeFontSize);
    p_.setFont(stripFont);
    p_.setPen(t.chromeText);
    for (int c = std::max(cFirst_, 0); c <= cLast_; ++c) {
        if (!item_.isColumnVisible(c)) {
            continue;
        }
        drawColumnStripCell(c);
    }
    for (int r = std::max(rFirst_, 0); r <= rLast_; ++r) {
        if (!item_.isRowVisible(r)) {
            continue;
        }
        drawStripCell(QRectF(rowAxis.left(), rowTop(r), rowAxis.width(), rowHeight(r)), QString::number(r + 1));
    }

}

// --the table name ----------------------------------------------------------------

void TableGraphicsItem::CellPainter::paintTitle()
{
    const Theme& t = appTheme();
    const QRectF title = item_.titleTextRect();
    if (!title.isEmpty()) {
        const QColor titleColor = Theme::color(theme_.titleColor, QColor("#1D2433"));
        QFont font = t.sans(t.titleFontSize, QFont::DemiBold);
        p_.setFont(font);
        p_.setPen(titleColor);
        const QString name = QString::fromStdString(grid_.name());
        const QRectF textRect = title.adjusted(0.0, 0.0, -6.0, 0.0);
        p_.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, name);

        // The SQL badge of a query table, right of its name.
        if (query_ != nullptr) {
            const QFontMetricsF metrics(font);
            const qreal advance = metrics.horizontalAdvance(name);
            const QRectF badge(textRect.left() + advance + 8.0, title.center().y() - 8.0, 30.0, 16.0);
            QPainterPath badgePath;
            badgePath.addRoundedRect(badge, 4.0, 4.0);
            p_.fillPath(badgePath, t.sqlBadge);
            QFont badgeFont = t.sans(9.0, QFont::Bold);
            p_.setFont(badgeFont);
            p_.setPen(Qt::white);
            p_.drawText(badge, Qt::AlignCenter, QStringLiteral("SQL"));
        }
    }
}

void TableGraphicsItem::CellPainter::drawStripCell(const QRectF& rect, const QString& label)
{
    if (rect.width() <= 0.0 || rect.height() <= 0.0) {
        return;
    }
    p_.drawText(rect, Qt::AlignCenter, label);
}

// The letter of a column in its strip cell, and — a formula column — the fx
// badge at its right, with a red dot when a data row of the column shows an
// error (doc 01 section 4).
void TableGraphicsItem::CellPainter::drawColumnStripCell(int c)
{
    const Theme& t = appTheme();
    const QRectF strip = item_.columnStripRect(c);
    if (strip.isEmpty()) {
        return;
    }
    const QRectF badge = item_.formulaBadgeRect(c);
    if (badge.isEmpty()) {
        drawStripCell(strip, QString::fromStdString(core::columnLabel(c)));
        return;
    }

    // The letter moves into what is left of the strip cell.
    const double letterRight = badge.left() - std::min(4.0, badge.left() - strip.left());
    if (letterRight - strip.left() >= 8.0) {
        p_.drawText(QRectF(strip.left(), strip.top(), letterRight - strip.left(), strip.height()), Qt::AlignCenter,
            QString::fromStdString(core::columnLabel(c)));
    }

    const QColor letterColor = t.chromeText;
    p_.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath path;
    path.addRoundedRect(badge, 4.0, 4.0);
    p_.fillPath(path, t.formulaBadgeFill);
    QFont font = t.sans(9.5, QFont::Bold);
    font.setItalic(true);
    p_.setFont(font);
    p_.setPen(t.formulaMark);
    // Right of centre: the red dot, when there is one, takes the corner.
    const double dotSpace = columnShowsError(c) ? 5.0 : 0.0;
    p_.drawText(badge.adjusted(-dotSpace, 0.0, -dotSpace, 0.5), Qt::AlignCenter, QStringLiteral("fx"));
    if (dotSpace > 0.0) {
        p_.setPen(Qt::NoPen);
        p_.setBrush(t.errorBadge);
        p_.drawEllipse(QPointF(badge.right() - 3.5, badge.top() + 3.5), 2.6, 2.6);
        p_.setBrush(Qt::NoBrush);
    }
    p_.setRenderHint(QPainter::Antialiasing, false);
    p_.setPen(letterColor);
}

bool TableGraphicsItem::CellPainter::columnShowsError(int c) const
{
    if (table_ == nullptr) {
        return false;
    }
    const core::EntityId colId = table_->colIdAt(c);
    for (std::size_t r = static_cast<std::size_t>(table_->firstBodyRow());
         r < table_->rows.size() - static_cast<std::size_t>(table_->footerRows()); ++r) {
        const auto cell = table_->rows[r].cells.find(colId);
        if (cell != table_->rows[r].cells.end() && cell->second.value.isError()) {
            return true;
        }
    }
    return false;
}

// -- pass 2: band backgrounds -----------------------------------------------------

void TableGraphicsItem::CellPainter::paintBands()
{
    if (contentWidth() <= 0.0 || contentHeight() <= 0.0) {
        return;
    }
    const QColor bodyFill = Theme::color(theme_.bodyFill, QColor("#FFFFFF"));
    const QColor headerFill = Theme::color(theme_.headerFill, QColor("#2F3E53"));
    const QColor alternatingFill = Theme::color(theme_.alternatingFill, QColor());
    const QColor footerFill = blended(headerFill, QColor(Qt::white), 0.72);

    p_.fillRect(QRectF(0.0, 0.0, contentWidth(), contentHeight()), bodyFill);

    // Header rows, footer rows, then alternating body rows.
    if (headerRows() > 0) {
        p_.fillRect(QRectF(0.0, 0.0, contentWidth(), rowTop(headerRows())), headerFill);
    }
    const int footerStart = rowCount() - footerRows();
    if (footerRows() > 0 && footerStart >= 0) {
        p_.fillRect(QRectF(0.0, rowTop(footerStart), contentWidth(), contentHeight() - rowTop(footerStart)), footerFill);
    }
    if (alternating() && alternatingFill.isValid()) {
        const int bodyEnd = footerStart < 0 ? rowCount() : footerStart;
        for (int r = std::max(rFirst_, headerRows()); r <= std::min(rLast_, bodyEnd - 1); ++r) {
            if ((r - headerRows()) % 2 == 1) {
                p_.fillRect(QRectF(0.0, rowTop(r), contentWidth(), rowHeight(r)), alternatingFill);
            }
        }
    }
    // Header columns overlay the body bands.
    if (headerCols() > 0) {
        const double width = colLeft(headerCols());
        const double top = rowTop(headerRows());
        const double bottom = footerRows() > 0 ? rowTop(footerStart) : contentHeight();
        if (bottom > top) {
            p_.fillRect(QRectF(0.0, top, width, bottom - top), headerFill);
        }
    }
}

// -- passes 3-6: cell backgrounds, grid lines, content, marks ----------------------

void TableGraphicsItem::CellPainter::paintCellRange(int r1, int r2, int c1, int c2)
{
    for (int r = std::max(r1, 0); r <= r2; ++r) {
        for (int c = std::max(c1, 0); c <= c2; ++c) {
            paintOneCell(r, c);
        }
    }
    paintGridLines(r1, r2, c1, c2);
}

void TableGraphicsItem::CellPainter::paintOneCell(int r, int c)
{
    if (isFilteredOut(r)) {
        return; // cells hidden by a filter are not drawn at all
    }
    if (const core::MergedBlock* block = blockAt(r, c); block != nullptr && (block->row != r || block->col != c)) {
        return; // the anchor paints the whole block
    }
    const QRectF rect = cellRect(r, c);
    if (rect.isEmpty()) {
        return;
    }

    const core::CellValue& value = grid_.valueAt(r, c);
    const core::CellFormat format = cellFormat(r, c);
    const core::CellStyle style = resolvedStyle(r, c);
    const core::CellStyle* ruleStyle = conditionalStyle(r, c);

    // Cell background: the cell style's colour, tinted by a matching rule.
    QColor bg = Theme::color(style.bgColor, QColor());
    if (ruleStyle != nullptr) {
        if (const QColor ruleBg = Theme::color(ruleStyle->bgColor, QColor()); ruleBg.isValid()) {
            bg = ruleBg;
        }
    }
    if (bg.isValid()) {
        p_.fillRect(rect, bg);
    }

    switch (format.kind) {
    case core::FormatKind::Checkbox:
    case core::FormatKind::StarRating:
    case core::FormatKind::Slider:
    case core::FormatKind::Stepper:
    case core::FormatKind::Popup:
        paintControl(r, c, rect, format);
        paintMarks(r, c, rect, value);
        return;
    default:
        break;
    }
    paintCellText(r, c, rect, style, value, format, ruleStyle);
    paintMarks(r, c, rect, value);
}

void TableGraphicsItem::CellPainter::paintCellText(int r, int c, const QRectF& rect, const core::CellStyle& style,
    const core::CellValue& value, const core::CellFormat& format, const core::CellStyle* ruleStyle)
{
    const QString text = QString::fromStdString(core::ValueFormatter::text(value, format, context_));
    if (text.isEmpty()) {
        return;
    }
    const bool headerBand = inHeaderBand(r, c);
    const QFont font = cellFont(style, headerBand);
    p_.setFont(font);
    QColor color = textColorOf(style, value, headerBand);
    if (ruleStyle != nullptr) {
        if (const QColor ruleColor = Theme::color(ruleStyle->textColor, QColor()); ruleColor.isValid()) {
            color = ruleColor;
        }
    }
    p_.setPen(color);

    const QRectF textRect = rect.adjusted(5.0, 1.0, -5.0, -1.0);
    const Qt::Alignment align = alignmentOf(style, value, format);

    if (style.wrapText) {
        p_.drawText(textRect, Qt::TextWordWrap | align, text);
        return;
    }

    // Text may overflow into empty right neighbours, Apple Numbers style, but
    // never over a non-empty cell, a merged block boundary or the card edge.
    const QFontMetricsF metrics(font);
    const qreal textWidth = metrics.horizontalAdvance(text);
    const bool overflowAllowed = (align & Qt::AlignLeft) != 0
        && (value.type() == core::CellValueType::String || value.type() == core::CellValueType::Json)
        && blockAt(r, c) == nullptr && textWidth > textRect.width();
    if (!overflowAllowed) {
        p_.drawText(textRect, align, text);
        return;
    }
    qreal limit = contentWidth();
    for (int k = c + 1; k < colCount(); ++k) {
        if (blockAt(r, k) != nullptr) {
            break; // a merged block boundary
        }
        if (grid_.hasCell(r, k) && !grid_.valueAt(r, k).isEmpty()) {
            break; // a non-empty cell
        }
        limit = colLeft(k) + colWidth(k);
        if (limit - textRect.left() >= textWidth || limit >= contentWidth() - 0.5) {
            break;
        }
    }
    limit = std::min(limit, contentWidth());
    if (limit <= textRect.left()) {
        return;
    }
    p_.save();
    p_.setClipRect(QRectF(textRect.left(), rect.top(), limit - textRect.left(), rect.height()));
    p_.drawText(QRectF(textRect.left(), textRect.top(), limit - textRect.left(), textRect.height()),
        Qt::AlignLeft | (align & Qt::AlignVertical_Mask), text);
    p_.restore();
}

void TableGraphicsItem::CellPainter::paintControl(int r, int c, const QRectF& rect, const core::CellFormat& format)
{
    const Theme& t = appTheme();
    std::string controlJson;
    if (table_ != nullptr) {
        if (const core::Cell* cell = table_->cell(table_->rowIdAt(r), table_->colIdAt(c)); cell != nullptr) {
            controlJson = cell->controlJson;
        }
    }
    const ControlParams params = controlParams(format, controlJson);
    const core::CellValue& value = grid_.valueAt(r, c);
    const double number = value.numeric().value_or(0.0);

    p_.setRenderHint(QPainter::Antialiasing, true);
    switch (format.kind) {
    case core::FormatKind::Checkbox: {
        const QRectF box = checkboxRect(rect);
        QPainterPath path;
        path.addRoundedRect(box, 4.0, 4.0);
        if (value.isEmpty()) {
            p_.fillPath(path, QColor(Qt::white));
            p_.setPen(QPen(t.chromeBorder, 1.2));
            p_.drawPath(path);
            break;
        }
        const bool checked = number != 0.0;
        p_.fillPath(path, checked ? t.selectionStroke : QColor(Qt::white));
        p_.setPen(QPen(checked ? t.selectionStroke : t.chromeBorder, 1.2));
        p_.drawPath(path);
        if (checked) {
            QPen check(Qt::white, 2.0);
            check.setCapStyle(Qt::RoundCap);
            check.setJoinStyle(Qt::RoundJoin);
            p_.setPen(check);
            const QPointF points[3] = {QPointF(box.left() + 3.5, box.center().y() + 0.5),
                QPointF(box.center().x() - 0.5, box.bottom() - 4.5), QPointF(box.right() - 3.5, box.top() + 4.5)};
            p_.drawPolyline(points, 3);
        }
        break;
    }
    case core::FormatKind::StarRating: {
        const QRectF band = starsRect(rect);
        const int maxStars = std::clamp(static_cast<int>(std::lround(params.max)), 1, kStarCount);
        const int filled = std::clamp(static_cast<int>(std::lround(number)), 0, maxStars);
        for (int i = 0; i < maxStars; ++i) {
            const QPointF center(band.left() + kStarSize / 2.0 + i * (kStarSize + kStarGap), band.center().y());
            const QPolygonF star = starPolygon(center, kStarSize / 2.0);
            if (i < filled) {
                p_.setPen(QPen(t.autofillHandle.darker(115), 1.0));
                p_.setBrush(t.autofillHandle);
                p_.drawPath(pathOf(star));
                p_.setBrush(Qt::NoBrush);
            } else {
                p_.setPen(QPen(t.chromeBorder, 1.0));
                p_.setBrush(Qt::NoBrush);
                p_.drawPolygon(star);
            }
        }
        break;
    }
    case core::FormatKind::Slider: {
        QRectF track = sliderTrackRect(rect);
        QPainterPath trackPath;
        trackPath.addRoundedRect(track, kSliderTrackHeight / 2.0, kSliderTrackHeight / 2.0);
        p_.fillPath(trackPath, QColor("#D9DEE7"));
        const double span = std::max(1e-9, params.max - params.min);
        const double fraction = std::clamp((number - params.min) / span, 0.0, 1.0);
        if (fraction > 0.0) {
            QRectF filled(track.left(), track.top(), track.width() * fraction, track.height());
            QPainterPath filledPath;
            filledPath.addRoundedRect(filled, kSliderTrackHeight / 2.0, kSliderTrackHeight / 2.0);
            p_.fillPath(filledPath, t.selectionStroke);
        }
        const QPointF knob(track.left() + track.width() * fraction, track.center().y());
        p_.setPen(QPen(t.selectionStroke, 1.5));
        p_.setBrush(QColor(Qt::white));
        p_.drawEllipse(knob, kSliderKnobRadius, kSliderKnobRadius);
        p_.setBrush(Qt::NoBrush);
        break;
    }
    case core::FormatKind::Stepper: {
        // The formatted value at the left, the up/down buttons at the right.
        const QRectF buttons = stepperButtonsRect(rect);
        QString text = QString::fromStdString(core::ValueFormatter::text(value, format, context_));
        if (text.isEmpty()) {
            text = QStringLiteral("0");
        }
        const core::CellStyle style = resolvedStyle(r, c);
        p_.setFont(cellFont(style, inHeaderBand(r, c)));
        p_.setPen(textColorOf(style, value, inHeaderBand(r, c)));
        const QRectF textRect = rect.adjusted(5.0, 1.0, -(buttons.width() + 6.0), -1.0);
        p_.drawText(textRect, alignmentOf(style, value, format), text);

        p_.setPen(QPen(t.chromeBorder, 1.0));
        p_.setBrush(QColor(Qt::white));
        p_.drawRoundedRect(buttons, 3.0, 3.0);
        p_.setBrush(Qt::NoBrush);
        p_.setPen(QPen(t.handleGlyph, 1.4));
        const double midX = buttons.center().x();
        const double topCenter = buttons.top() + buttons.height() * 0.25;
        const double bottomCenter = buttons.top() + buttons.height() * 0.75;
        const double half = 3.2;
        p_.drawLine(QPointF(midX - half, topCenter + 1.4), QPointF(midX, topCenter - 1.4));
        p_.drawLine(QPointF(midX, topCenter - 1.4), QPointF(midX + half, topCenter + 1.4));
        p_.drawLine(QPointF(midX - half, bottomCenter - 1.4), QPointF(midX, bottomCenter + 1.4));
        p_.drawLine(QPointF(midX, bottomCenter + 1.4), QPointF(midX + half, bottomCenter - 1.4));
        break;
    }
    case core::FormatKind::Popup: {
        // The value text with a chevron at the right.
        QString text = QString::fromStdString(core::ValueFormatter::text(value, format, context_));
        if (text.isEmpty() && !params.options.empty()) {
            text = QString::fromStdString(params.options.front());
        }
        const core::CellStyle style = resolvedStyle(r, c);
        p_.setFont(cellFont(style, inHeaderBand(r, c)));
        p_.setPen(textColorOf(style, value, inHeaderBand(r, c)));
        const QRectF textRect = rect.adjusted(6.0, 1.0, -16.0, -1.0);
        p_.drawText(textRect, Qt::AlignHCenter | (alignmentOf(style, value, format) & Qt::AlignVertical_Mask), text);
        const double chevronX = rect.right() - 9.0;
        const double chevronY = rect.center().y();
        p_.setPen(QPen(t.chromeText, 1.6));
        p_.drawLine(QPointF(chevronX - 3.0, chevronY - 1.5), QPointF(chevronX, chevronY + 1.5));
        p_.drawLine(QPointF(chevronX, chevronY + 1.5), QPointF(chevronX + 3.0, chevronY - 1.5));
        break;
    }
    default:
        break;
    }
    p_.setRenderHint(QPainter::Antialiasing, false);
}

void TableGraphicsItem::CellPainter::paintMarks(int r, int c, const QRectF& rect, const core::CellValue& value)
{
    p_.setRenderHint(QPainter::Antialiasing, true);
    if (value.isError()) {
        // The red triangle in the top-right corner of an error cell.
        QPolygonF triangle;
        triangle.append(QPointF(rect.right() - 10.0, rect.top() + 1.0));
        triangle.append(QPointF(rect.right() - 1.0, rect.top() + 1.0));
        triangle.append(QPointF(rect.right() - 1.0, rect.top() + 10.0));
        p_.setPen(Qt::NoPen);
        p_.setBrush(appTheme().errorBadge);
        p_.drawPolygon(triangle);
        p_.setBrush(Qt::NoBrush);
    }
    if (isPending(r, c)) {
        // A small amber dot on cells of formula columns still computing.
        p_.setPen(Qt::NoPen);
        p_.setBrush(appTheme().pendingGlow);
        p_.drawEllipse(QPointF(rect.right() - 4.0, rect.bottom() - 4.0), 2.5, 2.5);
        p_.setBrush(Qt::NoBrush);
    }
    p_.setRenderHint(QPainter::Antialiasing, false);
}

void TableGraphicsItem::CellPainter::paintGridLines(int r1, int r2, int c1, int c2)
{
    const QColor gridColor = Theme::color(theme_.gridlineColor, QColor());
    const bool horizontal = theme_.showHorizontalGrid && gridColor.isValid();
    const bool vertical = theme_.showVerticalGrid && gridColor.isValid();
    if ((!horizontal && !vertical) || r2 < r1 || c2 < c1) {
        return;
    }
    p_.setRenderHint(QPainter::Antialiasing, false);
    p_.setPen(QPen(gridColor, 1.0));
    const double x1 = colLeft(std::max(c1, 0));
    const double x2 = c2 + 1 < colCount() ? colLeft(c2 + 1) : contentWidth();
    const double y1 = rowTop(std::max(r1, 0));
    const double y2 = r2 + 1 < rowCount() ? rowTop(r2 + 1) : contentHeight();

    if (horizontal) {
        for (int r = std::max(r1, 1); r <= r2; ++r) {
            const double y = rowTop(r) - 0.5;
            // Skip the parts of the boundary that run through a merged block.
            double runStart = x1;
            bool skipRun = false;
            for (int c = std::max(c1, 0); c <= c2; ++c) {
                const bool throughBlock = [this, r, c] {
                    if (!m_.hasMerged) {
                        return false;
                    }
                    const auto* above = m_.merged.blockAt(r - 1, c);
                    const auto* below = m_.merged.blockAt(r, c);
                    return above != nullptr && above == below;
                }();
                if (throughBlock != skipRun) {
                    if (!skipRun && colLeft(c) > runStart) {
                        p_.drawLine(QPointF(runStart, y), QPointF(colLeft(c), y));
                    }
                    runStart = colLeft(c);
                    skipRun = throughBlock;
                }
            }
            if (!skipRun && x2 > runStart) {
                p_.drawLine(QPointF(runStart, y), QPointF(x2, y));
            }
        }
    }
    if (vertical) {
        for (int c = std::max(c1, 1); c <= c2; ++c) {
            const double x = colLeft(c) - 0.5;
            double runStart = y1;
            bool skipRun = false;
            for (int r = std::max(r1, 0); r <= r2; ++r) {
                const bool throughBlock = [this, r, c] {
                    if (!m_.hasMerged) {
                        return false;
                    }
                    const auto* left = m_.merged.blockAt(r, c - 1);
                    const auto* right = m_.merged.blockAt(r, c);
                    return left != nullptr && left == right;
                }();
                if (throughBlock != skipRun) {
                    if (!skipRun && rowTop(r) > runStart) {
                        p_.drawLine(QPointF(x, runStart), QPointF(x, rowTop(r)));
                    }
                    runStart = rowTop(r);
                    skipRun = throughBlock;
                }
            }
            if (!skipRun && y2 > runStart) {
                p_.drawLine(QPointF(x, runStart), QPointF(x, y2));
            }
        }
    }
}

void TableGraphicsItem::CellPainter::paintBandBorders()
{
    if (contentWidth() <= 0.0 || contentHeight() <= 0.0) {
        return;
    }
    const QColor border = Theme::color(theme_.borderColor, QColor());
    if (!border.isValid()) {
        return;
    }
    p_.setRenderHint(QPainter::Antialiasing, false);
    QPen pen(border, 1.5);
    p_.setPen(pen);
    if (headerRows() > 0) {
        const double y = rowTop(headerRows()) - 0.75;
        p_.drawLine(QPointF(0.0, y), QPointF(contentWidth(), y));
    }
    const int footerStart = rowCount() - footerRows();
    if (footerRows() > 0 && footerStart > 0) {
        const double y = rowTop(footerStart) - 0.75;
        p_.drawLine(QPointF(0.0, y), QPointF(contentWidth(), y));
    }
    if (headerCols() > 0) {
        const double x = colLeft(headerCols()) - 0.75;
        p_.drawLine(QPointF(x, 0.0), QPointF(x, contentHeight()));
    }
    // The border around the whole cell area.
    p_.drawRect(QRectF(0.0, 0.0, contentWidth(), contentHeight()).adjusted(0.0, 0.0, -0.0, -0.0));
}

// -- pass 7: overlays -----------------------------------------------------------------

void TableGraphicsItem::CellPainter::paintOverlays()
{
    // Reference highlights of the formula being edited.
    p_.setRenderHint(QPainter::Antialiasing, true);
    for (const ReferenceHighlight& highlight : item_.highlights_) {
        if (highlight.tableId != core::kInvalidId && highlight.tableId != item_.id()) {
            continue;
        }
        const QRectF rect = item_.rangeRect(highlight.range);
        if (rect.isEmpty()) {
            continue;
        }
        QPen pen(highlight.color, 2.0);
        if (!highlight.active) {
            pen.setStyle(Qt::DashLine);
        }
        p_.setPen(pen);
        p_.setBrush(Qt::NoBrush);
        p_.drawRect(rect.adjusted(1.0, 1.0, -1.0, -1.0));
    }

    // The selection: translucent fill, a 1.5 px frame, the autofill dot of a
    // single cell, and the strip cells of whole row/column selections.
    if (item_.selection_.has_value()) {
        const CellRange selection = item_.selection_->normalized();
        const QRectF rect = item_.rangeRect(selection);
        if (!rect.isEmpty()) {
            p_.fillRect(rect, appTheme().selectionFill);
        }
        QPen pen(appTheme().selectionStroke, 1.5);
        p_.setPen(pen);
        p_.setBrush(Qt::NoBrush);
        p_.drawRect(rect.adjusted(0.75, 0.75, -0.75, -0.75));
        if (selection.isSingleCell()) {
            p_.setPen(QPen(Qt::white, 1.0));
            p_.setBrush(appTheme().autofillHandle);
            p_.drawEllipse(rect.bottomRight(), 4.0, 4.0);
            p_.setBrush(Qt::NoBrush);
        }
        if (item_.active_) {
            const bool wholeRows = selection.col1 <= 0 && selection.col2 >= colCount() - 1;
            const bool wholeCols = selection.row1 <= 0 && selection.row2 >= rowCount() - 1;
            if (wholeRows) {
                for (int r = std::max(selection.row1, rFirst_); r <= std::min(selection.row2, rLast_); ++r) {
                    if (!item_.isRowVisible(r)) {
                        continue;
                    }
                    p_.fillRect(QRectF(item_.rowAxisRect().left(), rowTop(r), item_.rowAxisRect().width(), rowHeight(r)),
                        appTheme().chromeSelectedFill);
                    drawStripCell(QRectF(item_.rowAxisRect().left(), rowTop(r), item_.rowAxisRect().width(),
                                      rowHeight(r)),
                        QString::number(r + 1));
                }
            }
            if (wholeCols) {
                for (int c = std::max(selection.col1, cFirst_); c <= std::min(selection.col2, cLast_); ++c) {
                    if (!item_.isColumnVisible(c)) {
                        continue;
                    }
                    const QRectF strip(colLeft(c), item_.columnAxisRect().top(), colWidth(c),
                        item_.columnAxisRect().height());
                    p_.fillRect(strip, appTheme().chromeSelectedFill);
                    drawColumnStripCell(c);
                }
            }
        }
    }
    p_.setRenderHint(QPainter::Antialiasing, false);
}

// The handles of the active table: the move ring, the add-column and add-row
// handles and the corner handle.
void TableGraphicsItem::CellPainter::paintHandles()
{
    const Theme& t = appTheme();
    p_.setRenderHint(QPainter::Antialiasing, true);
    auto circle = [&](const QRectF& rect, double stroke) {
        QPainterPath path;
        path.addEllipse(rect);
        p_.fillPath(path, t.handleFill);
        p_.setPen(QPen(t.handleStroke, stroke));
        p_.drawPath(path);
    };
    auto rounded = [&](const QRectF& rect) {
        QPainterPath path;
        path.addRoundedRect(rect, 3.5, 3.5);
        p_.fillPath(path, t.handleFill);
        p_.setPen(QPen(t.handleStroke, 1.2));
        p_.drawPath(path);
    };

    // (●) with the four-way arrow glyph, centred on the card's top-left corner.
    const QRectF move = item_.moveHandleRect();
    circle(move, 1.5);
    p_.setPen(QPen(t.handleGlyph, 1.6, Qt::SolidLine, Qt::RoundCap));
    const QPointF center = move.center();
    const double arm = move.width() * 0.30;
    const double head = 2.6;
    p_.drawLine(center + QPointF(-arm, 0), center + QPointF(arm, 0));
    p_.drawLine(center + QPointF(0, -arm), center + QPointF(0, arm));
    p_.drawLine(center + QPointF(-arm, 0), center + QPointF(-arm + head, -head));
    p_.drawLine(center + QPointF(-arm, 0), center + QPointF(-arm + head, head));
    p_.drawLine(center + QPointF(arm, 0), center + QPointF(arm - head, -head));
    p_.drawLine(center + QPointF(arm, 0), center + QPointF(arm - head, head));
    p_.drawLine(center + QPointF(0, -arm), center + QPointF(-head, -arm + head));
    p_.drawLine(center + QPointF(0, -arm), center + QPointF(head, -arm + head));
    p_.drawLine(center + QPointF(0, arm), center + QPointF(-head, arm - head));
    p_.drawLine(center + QPointF(0, arm), center + QPointF(head, arm - head));

    // [=] right of the last column.
    const QRectF colHandle = item_.addColumnHandleRect();
    rounded(colHandle);
    p_.setPen(QPen(t.handleGlyph, 1.6, Qt::SolidLine, Qt::RoundCap));
    const double width = colHandle.width() * 0.36;
    const QPointF colCenter = colHandle.center();
    p_.drawLine(QPointF(colCenter.x() - width / 2.0, colCenter.y() - 2.5), QPointF(colCenter.x() + width / 2.0, colCenter.y() - 2.5));
    p_.drawLine(QPointF(colCenter.x() - width / 2.0, colCenter.y() + 2.5), QPointF(colCenter.x() + width / 2.0, colCenter.y() + 2.5));

    // [||] below the last row.
    const QRectF rowHandle = item_.addRowHandleRect();
    rounded(rowHandle);
    const QPointF rowCenter = rowHandle.center();
    const double height = rowHandle.height() * 0.36;
    p_.drawLine(QPointF(rowCenter.x() - 2.5, rowCenter.y() - height / 2.0), QPointF(rowCenter.x() - 2.5, rowCenter.y() + height / 2.0));
    p_.drawLine(QPointF(rowCenter.x() + 2.5, rowCenter.y() - height / 2.0), QPointF(rowCenter.x() + 2.5, rowCenter.y() + height / 2.0));

    // [○] at the outer corner next to both.
    const QRectF corner = item_.addCornerHandleRect();
    circle(corner, 1.2);
    p_.setPen(QPen(t.handleGlyph, 1.4));
    p_.drawEllipse(corner.center(), 2.4, 2.4);
    p_.setRenderHint(QPainter::Antialiasing, false);
}

// -- pass 8: sticky frozen bands -----------------------------------------------------

void TableGraphicsItem::CellPainter::paintStickyBands()
{
    const double pinnedTop = exposed_.top();
    const double pinnedLeft = exposed_.left();

    if (freezeRows() && headerRows() > 0 && pinnedTop > 0.0) {
        const double bandHeight = rowTop(headerRows());
        if (bandHeight > 0.0) {
            p_.save();
            p_.translate(0.0, pinnedTop);
            p_.setClipRect(QRectF(0.0, 0.0, contentWidth(), bandHeight));
            p_.fillRect(QRectF(0.0, 0.0, contentWidth(), bandHeight),
                Theme::color(theme_.headerFill, QColor("#2F3E53")));
            paintCellRange(0, headerRows() - 1, cFirst_, cLast_);
            // The stronger band border at the bottom of the header.
            if (const QColor border = Theme::color(theme_.borderColor, QColor()); border.isValid()) {
                p_.setPen(QPen(border, 1.5));
                p_.drawLine(QPointF(0.0, bandHeight - 0.75), QPointF(contentWidth(), bandHeight - 0.75));
            }
            p_.restore();
            // The light shadow line under the pinned band.
            drawShadowLine(QLineF(0.0, pinnedTop + bandHeight, contentWidth(), pinnedTop + bandHeight));
        }
    }
    if (freezeCols() && headerCols() > 0 && pinnedLeft > 0.0) {
        const double bandWidth = colLeft(headerCols());
        if (bandWidth > 0.0) {
            p_.save();
            p_.translate(pinnedLeft, 0.0);
            const double clipTop = std::max(exposed_.top(), 0.0);
            const double clipBottom = std::max(exposed_.bottom(), 0.0);
            p_.setClipRect(QRectF(0.0, clipTop, bandWidth, std::max(0.0, clipBottom - clipTop)));
            p_.fillRect(QRectF(0.0, 0.0, bandWidth, contentHeight()),
                Theme::color(theme_.headerFill, QColor("#2F3E53")));
            paintCellRange(rFirst_, rLast_, 0, headerCols() - 1);
            if (const QColor border = Theme::color(theme_.borderColor, QColor()); border.isValid()) {
                p_.setPen(QPen(border, 1.5));
                p_.drawLine(QPointF(bandWidth - 0.75, clipTop), QPointF(bandWidth - 0.75, clipBottom));
            }
            p_.restore();
            drawShadowLine(QLineF(pinnedLeft + bandWidth, 0.0, pinnedLeft + bandWidth, contentHeight()));
        }
    }
}

void TableGraphicsItem::CellPainter::drawShadowLine(const QLineF& line)
{
    p_.setRenderHint(QPainter::Antialiasing, false);
    const bool horizontal = std::fabs(line.dy()) < 0.5;
    QRectF fade = QRectF(line.p1(), line.p2()).normalized();
    if (horizontal) {
        fade.adjust(0.0, 0.0, 0.0, 4.0);
    } else {
        fade.adjust(0.0, 0.0, 4.0, 0.0);
    }
    QLinearGradient gradient(fade.topLeft(), fade.bottomLeft());
    if (!horizontal) {
        gradient = QLinearGradient(fade.topLeft(), fade.topRight());
    }
    gradient.setColorAt(0.0, QColor(20, 26, 38, 42));
    gradient.setColorAt(1.0, QColor(20, 26, 38, 0));
    p_.fillRect(fade, gradient);
    p_.setPen(QPen(QColor(20, 26, 38, 55), 1.0));
    p_.drawLine(line);
    p_.setRenderHint(QPainter::Antialiasing, false);
}

void TableGraphicsItem::CellPainter::paintQueryError()
{
    // The message goes into the first body row; without one (the SQL engine
    // clears the result on failure) it lands on a default row below the
    // header, on whatever width the card has left.
    QRectF rect;
    if (rowCount() >= 2 && colCount() > 0) {
        rect = QRectF(0.0, rowTop(1), contentWidth(), rowHeight(1));
    } else {
        const double top = headerRows() > 0 ? rowTop(headerRows()) : 0.0;
        const double width = contentWidth() > 0.0
            ? contentWidth()
            : item_.cardRect().width() - 2.0 * ch_.padding;
        rect = QRectF(0.0, top, width, query_->defaultRowHeight);
    }
    rect = rect.intersected(item_.cardRect().adjusted(2.0, 2.0, -2.0, -2.0));
    if (rect.isEmpty()) {
        return;
    }
    p_.save();
    p_.setClipRect(rect);
    QFont font = appTheme().sans(appTheme().cellFontSize);
    p_.setFont(font);
    p_.setPen(appTheme().errorText);
    p_.drawText(rect.adjusted(6.0, 1.0, -6.0, -1.0), Qt::AlignLeft | Qt::AlignVCenter,
        QString::fromStdString(query_->lastError));
    p_.restore();
}

// -- model lookups -------------------------------------------------------------------

core::CellFormat TableGraphicsItem::CellPainter::cellFormat(int r, int c) const
{
    if (const core::CellFormat* found = doc_.formats().find(grid_.formatIdAt(r, c))) {
        return *found;
    }
    return {};
}

core::CellStyle TableGraphicsItem::CellPainter::resolvedStyle(int r, int c) const
{
    core::CellStyle style;
    if (r < 0 || c < 0 || r >= rowCount() || c >= colCount() || table_ == nullptr) {
        return style;
    }
    const auto columnStyle = doc_.styles().get(table_->cols[static_cast<std::size_t>(c)].styleId, core::CellStyle{});
    style = columnStyle;
    overlayStyle(style, doc_.styles().get(table_->rows[static_cast<std::size_t>(r)].styleId, core::CellStyle{}));
    if (const core::Cell* cell = table_->cell(table_->rowIdAt(r), table_->colIdAt(c)); cell != nullptr) {
        overlayStyle(style, doc_.styles().get(cell->styleId, core::CellStyle{}));
    }
    return style;
}

const core::CellStyle* TableGraphicsItem::CellPainter::conditionalStyle(int r, int c) const
{
    if (rules_.empty() || table_ == nullptr) {
        return nullptr;
    }
    // Rules apply to body cells only; the last matching rule wins.
    const int bodyEnd = rowCount() - footerRows();
    if (r < headerRows() || r >= bodyEnd || c < headerCols()) {
        return nullptr;
    }
    const core::CellStyle* found = nullptr;
    for (const ConditionalRule& rule : rules_) {
        if (ruleInScope(rule, grid_, r, c) && ruleMatches(rule, grid_, r, c)) {
            found = doc_.styles().find(rule.styleId);
        }
    }
    return found;
}

QFont TableGraphicsItem::CellPainter::cellFont(const core::CellStyle& style, bool headerBand) const
{
    const Theme& t = appTheme();
    QFont font(style.fontFamily.empty() ? t.sansFamily() : QString::fromStdString(style.fontFamily));
    font.setPointSizeF(style.fontSize > 0.0 ? style.fontSize : t.cellFontSize);
    font.setBold(style.bold || headerBand);
    font.setItalic(style.italic);
    font.setUnderline(style.underline);
    font.setStrikeOut(style.strike);
    return font;
}

QColor TableGraphicsItem::CellPainter::textColorOf(const core::CellStyle& style, const core::CellValue& value,
    bool headerBand) const
{
    if (value.isError()) {
        return appTheme().errorText;
    }
    if (const QColor color = Theme::color(style.textColor, QColor()); color.isValid()) {
        return color;
    }
    if (headerBand) {
        return Theme::color(theme_.headerText, QColor("#FFFFFF"));
    }
    return appTheme().titleText;
}

Qt::Alignment TableGraphicsItem::CellPainter::alignmentOf(const core::CellStyle& style, const core::CellValue& value,
    const core::CellFormat& format) const
{
    Qt::Alignment horizontal = Qt::AlignLeft;
    switch (style.hAlign) {
    case core::HAlign::Left: horizontal = Qt::AlignLeft; break;
    case core::HAlign::Center: horizontal = Qt::AlignHCenter; break;
    case core::HAlign::Right: horizontal = Qt::AlignRight; break;
    case core::HAlign::Auto:
        horizontal = core::ValueFormatter::alignCenter(value, format) ? Qt::AlignHCenter
            : core::ValueFormatter::alignRight(value, format)         ? Qt::AlignRight
                                                                     : Qt::AlignLeft;
        break;
    }
    Qt::Alignment vertical = Qt::AlignVCenter;
    switch (style.vAlign) {
    case core::VAlign::Top: vertical = Qt::AlignTop; break;
    case core::VAlign::Bottom: vertical = Qt::AlignBottom; break;
    case core::VAlign::Middle: vertical = Qt::AlignVCenter; break;
    }
    return horizontal | vertical;
}

} // namespace ousia::ui
