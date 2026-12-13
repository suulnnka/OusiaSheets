#pragma once

#include "core/model/CanvasObject.h"
#include "core/types/EntityId.h"

#include <QGraphicsObject>
#include <QPointF>
#include <QRectF>

#include <cstdint>

namespace ousia::ui {

// Base of the items that are not tables: charts, text boxes, shapes and
// pictures. It holds the model object and draws the selection frame with its
// handles. What a drag means is decided by the canvas controller, with the
// static helpers below, which work on plain rectangles and are easy to test.
//
// Item coordinates: (0, 0) is the top-left corner of the object, as
// core::CanvasObject's bounds describe it; pos() is set from the model.
class CanvasObjectItem : public QGraphicsObject {
    Q_OBJECT

public:
    enum class Handle : std::uint8_t {
        None,
        TopLeft,
        Top,
        TopRight,
        Right,
        BottomRight,
        Bottom,
        BottomLeft,
        Left,
        Rotate,
    };

    static constexpr double kHandleSize = 9.0;
    // How far from a handle a click still grabs it.
    static constexpr double kHandleHitTolerance = 4.0;
    // The rotate handle floats this far above the top-centre.
    static constexpr double kRotateHandleDistance = 22.0;
    // Nothing is resized smaller than this.
    static constexpr double kMinimumSize = 12.0;

    explicit CanvasObjectItem(core::CanvasObject& object, QGraphicsItem* parent = nullptr);
    ~CanvasObjectItem() override;

    core::CanvasObject& object() const { return object_; }
    core::EntityId id() const { return object_.id(); }
    // Copies geometry, rotation and flags from the model.
    virtual void syncFromModel();

    // Shows or hides the selection frame.
    void setFrameShown(bool shown);
    bool isFrameShown() const;

    // The object's rectangle in item coordinates.
    QRectF objectRect() const;

    // ---- painting ----------------------------------------------------------------------
    // Contains the object and, when shown, the frame with its handles.
    QRectF boundingRect() const override;
    // Paints the selection frame; subclasses paint their content first.
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

    // ---- geometry helpers (pure) ---------------------------------------------------------
    // The handle *p* is on; None when it is on neither a handle nor its
    // neighbourhood. Pictured in the rectangle's coordinates.
    static Handle handleAt(const QRectF& objectRect, const QPointF& p, double tolerance = kHandleHitTolerance);
    // The rectangle that results from dragging *handle* from *start* to *end*
    // (both in the same coordinates). KeepAspect scales uniformly from the
    // opposite corner; constrainAxis moves only along the larger component.
    static QRectF dragged(const QRectF& objectRect, Handle handle, const QPointF& start, const QPointF& end,
        bool keepAspect = false, bool constrainAxis = false);
    // The eight handle rectangles and the rotate handle, in the rectangle's coordinates.
    static QVector<QRectF> handleRects(const QRectF& objectRect);
    static QRectF rotateHandleRect(const QRectF& objectRect);

private:
    core::CanvasObject& object_;
    bool frame_ = false;
};

} // namespace ousia::ui
