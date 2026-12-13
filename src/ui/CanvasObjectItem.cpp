#include "ui/CanvasObjectItem.h"

#include "ui/Theme.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <array>
#include <cmath>

namespace ousia::ui {

namespace {

// *rect* grown by *tolerance* on every side (the grab neighbourhood of a handle).
QRectF grown(const QRectF& rect, double tolerance)
{
    return rect.adjusted(-tolerance, -tolerance, tolerance, tolerance);
}

} // namespace

CanvasObjectItem::CanvasObjectItem(core::CanvasObject& object, QGraphicsItem* parent)
    : QGraphicsObject(parent)
    , object_(object)
{
    syncFromModel();
}

CanvasObjectItem::~CanvasObjectItem() = default;

void CanvasObjectItem::syncFromModel()
{
    prepareGeometryChange();
    setPos(object_.x(), object_.y());
    // The object's own transform origin is its top-left corner.
    setTransformOriginPoint(0.0, 0.0);
    setRotation(object_.rotation());
    setVisible(object_.isVisible());
    setZValue(static_cast<double>(object_.zIndex()));
    update();
}

void CanvasObjectItem::setFrameShown(bool shown)
{
    if (frame_ == shown) {
        return;
    }
    prepareGeometryChange();
    frame_ = shown;
    update();
}

bool CanvasObjectItem::isFrameShown() const
{
    return frame_;
}

QRectF CanvasObjectItem::objectRect() const
{
    return QRectF(0.0, 0.0, std::max(0.0, object_.width()), std::max(0.0, object_.height()));
}

QRectF CanvasObjectItem::boundingRect() const
{
    // Handles reach kHandleSize / 2 outside the object; the frame pen, the
    // lock glyph and antialiasing bleed share the rest of the margin.
    const double margin = kHandleSize + 1.0;
    double top = -margin;
    if (frame_ && !object_.isLocked()) {
        top = -(kRotateHandleDistance + kHandleSize);
    }
    return objectRect().adjusted(-margin, top, margin, margin);
}

void CanvasObjectItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* /*option*/, QWidget* /*widget*/)
{
    if (!frame_) {
        return;
    }
    const Theme& t = theme();
    const QRectF rect = objectRect();

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    // The selection outline around the object itself.
    QPen framePen(t.objectSelection, 1.5);
    framePen.setCapStyle(Qt::SquareCap);
    framePen.setJoinStyle(Qt::MiterJoin);
    painter->setPen(framePen);
    painter->setBrush(Qt::NoBrush);
    painter->drawRect(rect);

    if (object_.isLocked()) {
        // A locked object shows the frame, no handles and a small lock glyph.
        painter->translate(rect.topLeft());
        QPen shacklePen(t.objectSelection, 1.4);
        shacklePen.setCapStyle(Qt::RoundCap);
        QPainterPath shackle;
        shackle.moveTo(-2.6, -1.0);
        shackle.lineTo(-2.6, -3.6);
        shackle.arcTo(QRectF(-2.6, -6.2, 5.2, 5.2), 180.0, -180.0);
        shackle.lineTo(2.6, -1.0);
        painter->setPen(shacklePen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(shackle);
        painter->setPen(Qt::NoPen);
        painter->setBrush(t.objectSelection);
        painter->drawRoundedRect(QRectF(-4.5, -1.5, 9.0, 7.5), 2.0, 2.0);
        painter->setBrush(t.objectHandle);
        painter->drawEllipse(QPointF(0.0, 1.6), 1.1, 1.1);
    } else {
        painter->setPen(QPen(t.handleStroke, 1.0));
        painter->setBrush(t.objectHandle);
        for (const QRectF& handle : handleRects(rect)) {
            painter->drawRect(handle);
        }
        // The rotate handle floats above the top-centre on a thin stem.
        const QRectF rotate = rotateHandleRect(rect);
        const QPointF topCentre(rect.center().x(), rect.top());
        painter->drawLine(topCentre, rotate.center());
        painter->drawEllipse(rotate);
    }

    painter->restore();
}

// ---- geometry helpers ------------------------------------------------------------------------

QVector<QRectF> CanvasObjectItem::handleRects(const QRectF& rect)
{
    static constexpr std::size_t kHandleCount = 8;
    QVector<QRectF> rects;
    rects.reserve(static_cast<int>(kHandleCount));
    const double half = kHandleSize / 2.0;
    const double cx = rect.center().x();
    const double cy = rect.center().y();
    // Order: TopLeft, Top, TopRight, Right, BottomRight, Bottom, BottomLeft, Left.
    rects.append(QRectF(rect.left() - half, rect.top() - half, kHandleSize, kHandleSize));
    rects.append(QRectF(cx - half, rect.top() - half, kHandleSize, kHandleSize));
    rects.append(QRectF(rect.right() - half, rect.top() - half, kHandleSize, kHandleSize));
    rects.append(QRectF(rect.right() - half, cy - half, kHandleSize, kHandleSize));
    rects.append(QRectF(rect.right() - half, rect.bottom() - half, kHandleSize, kHandleSize));
    rects.append(QRectF(cx - half, rect.bottom() - half, kHandleSize, kHandleSize));
    rects.append(QRectF(rect.left() - half, rect.bottom() - half, kHandleSize, kHandleSize));
    rects.append(QRectF(rect.left() - half, cy - half, kHandleSize, kHandleSize));
    return rects;
}

QRectF CanvasObjectItem::rotateHandleRect(const QRectF& rect)
{
    const double half = kHandleSize / 2.0;
    return QRectF(rect.center().x() - half, rect.top() - kRotateHandleDistance - half, kHandleSize, kHandleSize);
}

CanvasObjectItem::Handle CanvasObjectItem::handleAt(const QRectF& rect, const QPointF& p, double tolerance)
{
    static constexpr std::array<Handle, 8> kHandles{
        Handle::TopLeft, Handle::Top, Handle::TopRight, Handle::Right,
        Handle::BottomRight, Handle::Bottom, Handle::BottomLeft, Handle::Left};

    const QVector<QRectF> rects = handleRects(rect);
    for (std::size_t i = 0; i < kHandles.size(); ++i) {
        if (grown(rects.at(static_cast<int>(i)), tolerance).contains(p)) {
            return kHandles[i];
        }
    }
    // The rotate handle grabs as a circle.
    const QPointF centre = rotateHandleRect(rect).center();
    const double radius = kHandleSize / 2.0 + tolerance;
    if (std::hypot(p.x() - centre.x(), p.y() - centre.y()) <= radius) {
        return Handle::Rotate;
    }
    return Handle::None;
}

QRectF CanvasObjectItem::dragged(const QRectF& rect, Handle handle, const QPointF& start, const QPointF& end,
    bool keepAspect, bool constrainAxis)
{
    if (handle == Handle::None || handle == Handle::Rotate) {
        return rect;
    }

    double dx = end.x() - start.x();
    double dy = end.y() - start.y();
    if (constrainAxis) {
        // Only the larger component of the drag is applied.
        if (std::abs(dx) >= std::abs(dy)) {
            dy = 0.0;
        } else {
            dx = 0.0;
        }
    }

    const bool movesLeft = handle == Handle::TopLeft || handle == Handle::BottomLeft || handle == Handle::Left;
    const bool movesRight = handle == Handle::TopRight || handle == Handle::BottomRight || handle == Handle::Right;
    const bool movesTop = handle == Handle::TopLeft || handle == Handle::Top || handle == Handle::TopRight;
    const bool movesBottom = handle == Handle::BottomLeft || handle == Handle::Bottom || handle == Handle::BottomRight;

    double left = rect.left() + (movesLeft ? dx : 0.0);
    double right = rect.right() + (movesRight ? dx : 0.0);
    double top = rect.top() + (movesTop ? dy : 0.0);
    double bottom = rect.bottom() + (movesBottom ? dy : 0.0);

    // Never smaller than kMinimumSize: the moved edge stops, the fixed edge
    // (the opposite corner or edge) stays put.
    if (movesLeft && right - left < kMinimumSize) {
        left = right - kMinimumSize;
    }
    if (movesRight && right - left < kMinimumSize) {
        right = left + kMinimumSize;
    }
    if (movesTop && bottom - top < kMinimumSize) {
        top = bottom - kMinimumSize;
    }
    if (movesBottom && bottom - top < kMinimumSize) {
        bottom = top + kMinimumSize;
    }

    if (keepAspect && rect.width() > 0.0 && rect.height() > 0.0) {
        const double aspect = rect.width() / rect.height();
        const double width = right - left;
        const double height = bottom - top;
        const double cx = rect.center().x();
        const double cy = rect.center().y();
        if (!movesLeft && !movesRight) {
            // Top / Bottom: the height drives and the width scales about the
            // opposite edge midpoint.
            const double newWidth = std::max(height * aspect, kMinimumSize);
            left = cx - newWidth / 2.0;
            right = cx + newWidth / 2.0;
        } else {
            // Corners scale about the opposite corner, Left / Right about the
            // opposite edge midpoint.
            const double newHeight = std::max(width / aspect, kMinimumSize);
            if (movesTop && !movesBottom) {
                top = bottom - newHeight;
            } else if (movesBottom && !movesTop) {
                bottom = top + newHeight;
            } else if (!movesTop && !movesBottom) {
                top = cy - newHeight / 2.0;
                bottom = cy + newHeight / 2.0;
            }
        }
    }

    return QRectF(QPointF(left, top), QPointF(right, bottom));
}

} // namespace ousia::ui
