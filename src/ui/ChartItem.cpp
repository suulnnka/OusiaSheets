#include "ui/ObjectItems.h"

#include "core/model/Chart.h"
#include "core/model/Document.h"
#include "core/model/Grid.h"
#include "ui/ChartRenderer.h"
#include "ui/TableGraphicsItem.h"
#include "ui/Theme.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <memory>

namespace ousia::ui {

namespace {

// A soft shadow painted as a few layered strokes of the card path. This stays
// inside CanvasObjectItem's bounding rect, which a QGraphicsDropShadowEffect
// would exceed without a matching boundingRect override.
void paintCardShadow(QPainter* painter, const QPainterPath& card)
{
    const Theme& t = theme();
    painter->save();
    painter->setBrush(Qt::NoBrush);
    for (int i = 1; i <= 5; ++i) {
        QColor color = t.cardShadow;
        color.setAlphaF(t.cardShadow.alphaF() * (1.0 - 0.19 * static_cast<double>(i - 1)));
        QPen pen(color, static_cast<double>(i) * 2.2);
        pen.setJoinStyle(Qt::RoundJoin);
        painter->setPen(pen);
        painter->drawPath(card.translated(0.0, t.cardShadowOffset * 0.7));
    }
    painter->restore();
}

} // namespace

ChartItem::ChartItem(core::Chart& chart, const core::DocumentModel& document, QGraphicsItem* parent)
    : CanvasObjectItem(chart, parent)
    , chart_(chart)
    , document_(document)
{
}

void ChartItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget)
{
    const Theme& t = theme();
    const QRectF card = objectRect();

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    if (card.width() > 1.0 && card.height() > 1.0) {
        QPainterPath cardPath;
        cardPath.addRoundedRect(card, t.cardRadius, t.cardRadius);
        paintCardShadow(painter, cardPath);
        painter->setPen(QPen(t.cardBorder, 1.0));
        painter->setBrush(t.cardFill);
        painter->drawPath(cardPath);

        const core::ChartData data = core::resolveChartData(document_, chart_);
        const QString title = QString::fromStdString(chart_.displayText());
        if (!title.isEmpty()) {
            // The bold chart title at the top-left, then the chart below it.
            const QFont titleFont = t.sans(t.chartFontSize + 2.0, QFont::Bold);
            const QFontMetricsF metrics(titleFont);
            const double pad = 14.0;
            const QRectF titleRect(card.left() + pad, card.top() + 8.0,
                std::max(10.0, card.width() - pad * 2.0), metrics.height());
            painter->setFont(titleFont);
            painter->setPen(QPen(t.titleText));
            painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter,
                metrics.elidedText(title, Qt::ElideRight, titleRect.width()));
            const double top = titleRect.bottom() + 4.0;
            const QRectF chartRect(card.left() + 6.0, top, std::max(8.0, card.width() - 12.0),
                std::max(8.0, card.bottom() - 6.0 - top));
            ChartRenderer::paint(painter, chartRect, data, chart_.chartType, chart_.configJson);
        } else {
            ChartRenderer::paint(painter, card.adjusted(6.0, 6.0, -6.0, -6.0), data, chart_.chartType,
                chart_.configJson);
        }
    }

    painter->restore();

    CanvasObjectItem::paint(painter, option, widget);
}

// ---- the canvas object factory ------------------------------------------------

std::unique_ptr<QGraphicsItem> createCanvasItem(const core::DocumentModel& document, core::CanvasObject& object,
    QGraphicsItem* parent)
{
    switch (object.type()) {
    case core::ObjectType::Table:
    case core::ObjectType::QueryTable: {
        core::Grid* grid = document.gridById(object.id());
        if (grid == nullptr) {
            return nullptr;
        }
        return std::make_unique<TableGraphicsItem>(document, *grid, parent);
    }
    case core::ObjectType::Chart: {
        auto* chart = dynamic_cast<core::Chart*>(&object);
        if (chart == nullptr) {
            return nullptr;
        }
        return std::make_unique<ChartItem>(*chart, document, parent);
    }
    case core::ObjectType::TextBox: {
        auto* text = dynamic_cast<core::TextBox*>(&object);
        if (text == nullptr) {
            return nullptr;
        }
        return std::make_unique<TextBoxItem>(*text, parent);
    }
    case core::ObjectType::Shape: {
        auto* shape = dynamic_cast<core::Shape*>(&object);
        if (shape == nullptr) {
            return nullptr;
        }
        return std::make_unique<ShapeItem>(*shape, parent);
    }
    case core::ObjectType::Image: {
        auto* image = dynamic_cast<core::Image*>(&object);
        if (image == nullptr) {
            return nullptr;
        }
        return std::make_unique<ImageItem>(*image, parent);
    }
    }
    return nullptr;
}

} // namespace ousia::ui
