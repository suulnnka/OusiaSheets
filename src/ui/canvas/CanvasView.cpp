// The canvas viewport: zoom, scroll and pan, with every other input handed to
// the interaction controller.
#include "ui/canvas/CanvasView.h"

#include "ui/canvas/CanvasInteractionController.h"

#include <QContextMenuEvent>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScrollBar>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>

namespace ousia::ui {

namespace {
constexpr int kMinZoomPercent = 25;
constexpr int kMaxZoomPercent = 400;
// The fixed steps of zoomIn / zoomOut (PRD section 8, the zoom menu).
constexpr std::array<int, 16> kZoomSteps{25, 33, 50, 67, 75, 90, 100, 110, 125, 150, 175, 200, 250, 300, 350, 400};
constexpr double kFitMargin = 40.0;
} // namespace

CanvasView::CanvasView(QWidget* parent)
    : QGraphicsView(parent)
{
    setObjectName("canvasView");
    setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
    setAlignment(Qt::Alignment(Qt::AlignmentFlag::AlignLeft) | Qt::AlignmentFlag::AlignTop);
    setDragMode(QGraphicsView::NoDrag);
    setTransformationAnchor(QGraphicsView::ViewportAnchor::NoAnchor);
    setResizeAnchor(QGraphicsView::ViewportAnchor::NoAnchor);
    setViewportUpdateMode(QGraphicsView::FullViewportUpdate);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    // Keyboard input belongs to the controller; the corner must not steal it.
    viewport()->setFocusPolicy(Qt::StrongFocus);
    // The pointer is followed with no button pressed: the row and column tabs
    // of a table come with a hover (doc 01 section 4.2).
    viewport()->setMouseTracking(true);
    if (QWidget* corner = cornerWidget()) {
        corner->setFocusPolicy(Qt::NoFocus);
    }
}

void CanvasView::setController(CanvasInteractionController* controller)
{
    controller_ = controller;
}

bool CanvasView::event(QEvent* event)
{
    // Tab and Backtab belong to the cells (PRD section 4.3): accepting the
    // shortcut override keeps the focus machinery from consuming them before
    // keyPressEvent sees them.
    if (event->type() == QEvent::ShortcutOverride && controller_ != nullptr) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) {
            key->accept();
            return true;
        }
    }
    return QGraphicsView::event(event);
}

bool CanvasView::viewportEvent(QEvent* event)
{
    // The pointer leaving the viewport is the one mouse event the controller
    // does not see through the mouse handlers.
    if (event->type() == QEvent::Leave && controller_ != nullptr) {
        controller_->onLeave();
    }
    return QGraphicsView::viewportEvent(event);
}

bool CanvasView::focusNextPrevChild(bool /*next*/)
{
    return false;
}

int CanvasView::zoomPercent() const
{
    return static_cast<int>(std::lround(transform().m11() * 100.0));
}

void CanvasView::setZoomPercent(int percent)
{
    // Anchored at the centre of the viewport.
    applyZoom(std::clamp(percent, kMinZoomPercent, kMaxZoomPercent) / 100.0,
        viewport()->rect().center());
}

void CanvasView::applyZoom(double scale, const QPointF& viewportAnchor)
{
    scale = std::clamp(scale, kMinZoomPercent / 100.0, kMaxZoomPercent / 100.0);
    const int before = zoomPercent();
    const QPointF sceneAnchor = mapToScene(viewportAnchor.toPoint());
    setTransform(QTransform::fromScale(scale, scale));
    if (scene() != nullptr) {
        // Keep the scene point under the anchor where it was.
        const QPointF moved = mapToScene(viewportAnchor.toPoint());
        const QPointF delta = sceneAnchor - moved;
        horizontalScrollBar()->setValue(qRound(horizontalScrollBar()->value() + delta.x() * scale));
        verticalScrollBar()->setValue(qRound(verticalScrollBar()->value() + delta.y() * scale));
    }
    if (zoomPercent() != before) {
        emit zoomChanged(zoomPercent());
    }
    emit viewportMoved();
}

void CanvasView::zoomAtPoint(const QPointF& viewportPos, double factor)
{
    const double current = transform().m11();
    applyZoom(current * factor, viewportPos);
}

void CanvasView::zoomIn()
{
    const int current = zoomPercent();
    const auto step = std::upper_bound(kZoomSteps.begin(), kZoomSteps.end(), current);
    setZoomPercent(step != kZoomSteps.end() ? *step : kMaxZoomPercent);
}

void CanvasView::zoomOut()
{
    const int current = zoomPercent();
    int target = kZoomSteps.front();
    for (const int step : kZoomSteps) {
        if (step < current) {
            target = step;
        }
    }
    setZoomPercent(target);
}

void CanvasView::zoomToFit()
{
    if (scene() == nullptr) {
        return;
    }
    QRectF bounds;
    for (QGraphicsItem* item : scene()->items()) {
        bounds = bounds.isNull() ? item->sceneBoundingRect() : bounds.united(item->sceneBoundingRect());
    }
    if (bounds.isEmpty()) {
        setZoomPercent(100);
        centerOn(0.0, 0.0);
        return;
    }
    const QRectF viewportRect = viewport()->rect();
    const double scaleX = viewportRect.width() > 2 * kFitMargin
        ? (viewportRect.width() - 2 * kFitMargin) / bounds.width()
        : 1.0;
    const double scaleY = viewportRect.height() > 2 * kFitMargin
        ? (viewportRect.height() - 2 * kFitMargin) / bounds.height()
        : 1.0;
    const double scale = std::clamp(std::min(scaleX, scaleY), kMinZoomPercent / 100.0, kMaxZoomPercent / 100.0);
    applyZoom(scale, viewportRect.center());
    ensureVisible(bounds, kFitMargin, kFitMargin);
    emit viewportMoved();
}

QRectF CanvasView::visibleSceneRect() const
{
    return mapToScene(viewport()->rect()).boundingRect();
}

void CanvasView::showSceneRect(const QRectF& sceneRect)
{
    ensureVisible(sceneRect, 60, 60);
    emit viewportMoved();
}

void CanvasView::setSpacePressed(bool pressed)
{
    spacePressed_ = pressed;
}

void CanvasView::wheelEvent(QWheelEvent* event)
{
    if (event->modifiers() & Qt::ControlModifier) {
        // Zoom around the pointer.
        const double delta = event->angleDelta().y() > 0 ? 1.15 : (event->angleDelta().y() < 0 ? 1.0 / 1.15 : 1.0);
        zoomAtPoint(event->position(), delta);
        event->accept();
        return;
    }
    // Plain wheel scrolls vertically, the horizontal wheel scrolls sideways.
    const QPoint delta = event->angleDelta();
    if (delta.y() != 0) {
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
    }
    if (delta.x() != 0) {
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
    }
    event->accept();
}

void CanvasView::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space && controller_ != nullptr && !controller_->isEditing()) {
        setSpacePressed(true);
        event->accept();
        return;
    }
    if (controller_ != nullptr && controller_->onKeyDown(event)) {
        event->accept();
        return;
    }
    QGraphicsView::keyPressEvent(event);
}

void CanvasView::keyReleaseEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space) {
        setSpacePressed(false);
        event->accept();
        return;
    }
    QGraphicsView::keyReleaseEvent(event);
}

void CanvasView::mousePressEvent(QMouseEvent* event)
{
    if ((event->button() == Qt::MiddleButton || (spacePressed_ && event->button() == Qt::LeftButton))
        && controller_ != nullptr && !controller_->isEditing()) {
        panning_ = true;
        panLastPos_ = event->pos();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (controller_ != nullptr) {
        controller_->onPress(event);
        event->accept();
        return;
    }
    QGraphicsView::mousePressEvent(event);
}

void CanvasView::mouseMoveEvent(QMouseEvent* event)
{
    if (panning_) {
        const QPoint delta = event->pos() - panLastPos_;
        panLastPos_ = event->pos();
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
        event->accept();
        return;
    }
    if (controller_ != nullptr) {
        controller_->onMove(event);
        event->accept();
        return;
    }
    QGraphicsView::mouseMoveEvent(event);
}

void CanvasView::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::MiddleButton && panning_) {
        panning_ = false;
        unsetCursor();
        event->accept();
        return;
    }
    if (panning_ && spacePressed_ && event->button() == Qt::LeftButton) {
        panning_ = false;
        unsetCursor();
        event->accept();
        return;
    }
    if (controller_ != nullptr) {
        controller_->onRelease(event);
        event->accept();
        return;
    }
    QGraphicsView::mouseReleaseEvent(event);
}

void CanvasView::contextMenuEvent(QContextMenuEvent* event)
{
    if (controller_ != nullptr) {
        controller_->onContextMenu(event);
        event->accept();
        return;
    }
    QGraphicsView::contextMenuEvent(event);
}

void CanvasView::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (panning_) {
        return;
    }
    if (controller_ != nullptr) {
        controller_->onDoubleClick(event);
        event->accept();
        return;
    }
    QGraphicsView::mouseDoubleClickEvent(event);
}

void CanvasView::scrollContentsBy(int dx, int dy)
{
    QGraphicsView::scrollContentsBy(dx, dy);
    if (dx != 0 || dy != 0) {
        emit viewportMoved();
    }
}

void CanvasView::resizeEvent(QResizeEvent* event)
{
    QGraphicsView::resizeEvent(event);
    emit viewportMoved();
}

} // namespace ousia::ui
