#include "ui/ObjectItems.h"

#include "ui/Theme.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace ousia::ui {

namespace {

// A five-pointed star: outer points every 72°, inner points between them.
constexpr double kStarInnerRatio = 0.382; // sin(18°) / sin(54°)

} // namespace

ShapeItem::ShapeItem(core::Shape& shape, QGraphicsItem* parent)
    : CanvasObjectItem(shape, parent)
    , shape_(shape)
{
}

QPainterPath ShapeItem::shapePath(std::string_view kind, const QRectF& rect, double cornerRadius)
{
    QPainterPath path;
    if (rect.width() <= 0.0 || rect.height() <= 0.0) {
        return path;
    }

    if (kind == "rect") {
        path.addRect(rect);
    } else if (kind == "rounded_rect") {
        const double radius = std::clamp(cornerRadius, 0.0, std::min(rect.width(), rect.height()) / 2.0);
        path.addRoundedRect(rect, radius, radius);
    } else if (kind == "ellipse") {
        path.addEllipse(rect);
    } else if (kind == "triangle") {
        path.moveTo(rect.center().x(), rect.top());
        path.lineTo(rect.right(), rect.bottom());
        path.lineTo(rect.left(), rect.bottom());
        path.closeSubpath();
    } else if (kind == "diamond") {
        path.moveTo(rect.center().x(), rect.top());
        path.lineTo(rect.right(), rect.center().y());
        path.lineTo(rect.center().x(), rect.bottom());
        path.lineTo(rect.left(), rect.center().y());
        path.closeSubpath();
    } else if (kind == "arrow") {
        // A right-pointing arrow: shaft 40 % of the height, head 50 % wide.
        const double cy = rect.center().y();
        const double shaftHeight = rect.height() * 0.4;
        const double headBase = rect.right() - rect.width() * 0.5;
        path.moveTo(rect.left(), cy - shaftHeight / 2.0);
        path.lineTo(headBase, cy - shaftHeight / 2.0);
        path.lineTo(headBase, rect.top());
        path.lineTo(rect.right(), cy);
        path.lineTo(headBase, rect.bottom());
        path.lineTo(headBase, cy + shaftHeight / 2.0);
        path.lineTo(rect.left(), cy + shaftHeight / 2.0);
        path.closeSubpath();
    } else if (kind == "line") {
        // A horizontal line through the middle; visible only as a stroke.
        path.moveTo(rect.left(), rect.center().y());
        path.lineTo(rect.right(), rect.center().y());
    } else if (kind == "star") {
        const QPointF centre = rect.center();
        const double outer = std::min(rect.width(), rect.height()) / 2.0;
        const double inner = outer * kStarInnerRatio;
        for (int i = 0; i < 10; ++i) {
            const double angle = qDegreesToRadians(-90.0 + 36.0 * static_cast<double>(i));
            const double radius = i % 2 == 0 ? outer : inner;
            const QPointF point(centre.x() + radius * std::cos(angle), centre.y() + radius * std::sin(angle));
            if (i == 0) {
                path.moveTo(point);
            } else {
                path.lineTo(point);
            }
        }
        path.closeSubpath();
    }
    // An unknown kind leaves the path empty.
    return path;
}

void ShapeItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget)
{
    const Theme& t = theme();
    const QRectF rect = objectRect();
    const QPainterPath path = shapePath(shape_.shapeKind, rect, shape_.cornerRadius);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    const QColor fill = Theme::color(shape_.fillColor, QColor());
    if (fill.isValid()) {
        painter->fillPath(path, fill);
    }
    const QColor stroke = Theme::color(shape_.strokeColor, QColor());
    if (stroke.isValid() && shape_.strokeWidth > 0.0) {
        QPen pen(stroke, shape_.strokeWidth);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter->strokePath(path, pen);
    }

    const QString caption = QString::fromStdString(shape_.text);
    if (!caption.isEmpty()) {
        QFont font = t.sans(shape_.fontSize > 0.0 ? shape_.fontSize : t.baseFontSize,
            shape_.bold ? QFont::Bold : QFont::Normal);
        painter->setFont(font);
        painter->setPen(QPen(Theme::color(shape_.textColor, QColor(75, 85, 99))));
        painter->drawText(rect.adjusted(8.0, 4.0, -8.0, -4.0), Qt::AlignCenter | static_cast<int>(Qt::TextWordWrap),
            caption);
    }

    painter->restore();

    CanvasObjectItem::paint(painter, option, widget);
}

} // namespace ousia::ui
