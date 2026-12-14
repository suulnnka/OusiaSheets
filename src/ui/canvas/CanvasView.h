#pragma once

#include <QGraphicsView>
#include <QPoint>

class QContextMenuEvent;
class QEvent;
class QKeyEvent;
class QMouseEvent;
class QResizeEvent;
class QWheelEvent;

namespace ousia::ui {

class CanvasInteractionController;

// The viewport of one sheet's canvas (doc 02 section 3.1): zooming with Ctrl +
// wheel around the pointer, scrolling with the plain and the horizontal wheel,
// panning with the middle button or the space key. Mouse and keyboard input
// is forwarded to the interaction controller, which owns what it means.
class CanvasView : public QGraphicsView {
    Q_OBJECT

public:
    explicit CanvasView(QWidget* parent = nullptr);

    void setController(CanvasInteractionController* controller);

    // 25 to 400 percent, kept as a scale transform.
    int zoomPercent() const;
    void setZoomPercent(int percent);
    void zoomIn();
    void zoomOut();
    // Everything on the sheet fills the view.
    void zoomToFit();
    // Zooms by *factor* keeping the scene point under *viewportPos* fixed.
    void zoomAtPoint(const QPointF& viewportPos, double factor);
    // The scene rectangle currently visible in the viewport.
    QRectF visibleSceneRect() const;
    // Scrolls *sceneRect* into view with a margin.
    void showSceneRect(const QRectF& sceneRect);
    // The space key is held (a press then pans).
    void setSpacePressed(bool pressed);
    bool isPanning() const { return panning_; }

signals:
    void zoomChanged(int percent);
    // The viewport moved (scroll or zoom): floating editors follow.
    void viewportMoved();

protected:
    bool event(QEvent* event) override;
    bool viewportEvent(QEvent* event) override;
    // The canvas keeps the keyboard; Tab navigates cells, not widgets.
    bool focusNextPrevChild(bool next) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void applyZoom(double scale, const QPointF& viewportAnchor);

    CanvasInteractionController* controller_ = nullptr;
    bool spacePressed_ = false;
    bool panning_ = false;
    QPoint panLastPos_;
};

} // namespace ousia::ui
