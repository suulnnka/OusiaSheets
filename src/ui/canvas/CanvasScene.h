#pragma once

#include "core/model/Document.h"
#include "core/types/EntityId.h"
#include "ui/Selection.h"

#include <QGraphicsScene>
#include <QLineF>
#include <QRectF>
#include <QString>

#include <optional>
#include <unordered_map>
#include <vector>

namespace ousia::app {
class DocumentSession;
}
namespace ousia::core {
class CanvasObject;
}

namespace ousia::ui {

class CanvasObjectItem;
class TableGraphicsItem;

// One sheet's canvas (doc 02 section 3.1): an item for every object of the
// sheet — a TableGraphicsItem for tables and query tables, a CanvasObjectItem
// for everything else — plus the overlay layer above them (rubber band,
// smart guides, insertion line, the autofill handle of the selection and the
// count badge of the add handles). The scene reads the model and paints; what
// a click means is decided by the interaction controller.
class CanvasScene : public QGraphicsScene {
    Q_OBJECT

public:
    // Z values above every document object (doc 02 section 3.1, guide layer).
    static constexpr double kGuideZ = 12000.0;
    static constexpr double kSelectionOverlayZ = 12100.0;
    static constexpr double kBandZ = 12500.0;

    explicit CanvasScene(app::DocumentSession& session, core::EntityId sheetId, QObject* parent = nullptr);
    ~CanvasScene() override;

    app::DocumentSession& session() const { return session_; }
    core::EntityId sheetId() const { return sheetId_; }

    TableGraphicsItem* tableItem(core::EntityId id) const;
    CanvasObjectItem* objectItem(core::EntityId id) const;
    QGraphicsItem* itemFor(core::EntityId id) const;
    // The objects of the sheet, without the overlays.
    std::vector<QGraphicsItem*> documentItems() const;
    // Union of the document items' bounding rectangles (scene coordinates).
    QRectF documentBounds() const;

    // (Re)creates one item per object of the sheet, in z-order.
    void rebuild();
    // Repaints what one unit of work changed.
    void applyEvents(const std::vector<core::DocumentChangeEvent>& events);
    // Selection frames, the active table's chrome and its cell range.
    void showSelection(const SelectionState& selection);
    // Hands each table item the highlights that name it.
    void showReferenceHighlights(const std::vector<ReferenceHighlight>& highlights);

    // ---- overlays (scene coordinates; empty arguments hide) ------------------------------
    void setSmartGuides(const std::vector<QLineF>& lines);
    void setRubberBand(const std::optional<QRectF>& rect);
    void setInsertionLine(const std::optional<QLineF>& line);
    // The yellow autofill dot at the bottom-right of a cell selection.
    void setAutofillHandle(const std::optional<QPointF>& pos);
    // "3" next to the mouse while an add handle is dragged.
    void setCountBadge(const QString& text, const std::optional<QPointF>& pos);

    const SelectionState& selection() const { return selection_; }

protected:
    void drawBackground(QPainter* painter, const QRectF& exposed) override;

private:
    QGraphicsItem* createItem(core::CanvasObject& object);
    void removeItemFor(core::EntityId id);
    // Brings one item back in line with the model (position, geometry,
    // visibility, z-order); recreates it when the model object was swapped.
    void syncItem(core::EntityId id);
    void ensureOverlays();
    // The region the selected chart reads, as a highlight on its table.
    std::vector<ReferenceHighlight> chartSourceHighlight() const;
    // The formula references and the chart source together, per table.
    void applyHighlights();

    app::DocumentSession& session_;
    core::EntityId sheetId_;
    std::unordered_map<core::EntityId, QGraphicsItem*> items_;
    SelectionState selection_;
    std::vector<ReferenceHighlight> highlights_;
    std::vector<ReferenceHighlight> chartHighlights_;

    QGraphicsRectItem* rubberBand_ = nullptr;
    QGraphicsLineItem* insertionLine_ = nullptr;
    std::vector<QGraphicsLineItem*> guideLines_;
    QGraphicsEllipseItem* autofillHandle_ = nullptr;
    QGraphicsRectItem* badgeBack_ = nullptr;
    QGraphicsSimpleTextItem* badgeText_ = nullptr;
};

} // namespace ousia::ui
