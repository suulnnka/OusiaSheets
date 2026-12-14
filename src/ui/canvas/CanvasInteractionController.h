#pragma once

#include "core/model/Document.h"
#include "core/types/CellFormat.h"
#include "core/types/EntityId.h"
#include "ui/CanvasObjectItem.h"
#include "ui/Selection.h"
#include "ui/TableGraphicsItem.h"

#include <QLineF>
#include <QObject>
#include <QPointF>
#include <QString>

#include <functional>
#include <optional>
#include <vector>

class QContextMenuEvent;
class QKeyEvent;
class QMouseEvent;

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

class CanvasScene;
class CanvasView;
class FormulaPopupEditor;
class InlineCellEditor;

// The interaction state machine (doc 02 section 3.3). It owns the selection,
// the two floating editors and the drag in progress, and issues every command
// the user's input produces. The view forwards mouse and keyboard events; the
// area drives programmatic navigation.
class CanvasInteractionController : public QObject {
    Q_OBJECT

public:
    enum class State {
        Idle,
        SelectingCells,
        RubberBandSelecting,
        DraggingObjects,
        ResizingObject,
        RotatingObject,
        SelectingAxis,
        ResizingAxis,
        ReorderingAxis,
        AutofillDragging,
        HandleDragging,   // the [=] [||] [○] add handles
        MovingTable,      // the (●) handle, the title or the card margin
        EditingText,      // inline cell / text box editor open
        EditingFormula,   // formula popup open
        PickingFormulaRef, // choosing cells on the canvas for a reference
        SliderDragging,   // a slider cell control previews
        Panning           // middle button / space drag (handled by the view)
    };

    explicit CanvasInteractionController(app::DocumentSession& session, CanvasView& view);
    ~CanvasInteractionController() override;

    CanvasScene* scene() const;

    // ---- input (called by the view) --------------------------------------------------
    void onPress(QMouseEvent* event);
    void onMove(QMouseEvent* event);
    void onRelease(QMouseEvent* event);
    void onDoubleClick(QMouseEvent* event);
    // A right click selects what is under the cursor, as a left click on
    // something not selected yet would, and asks for the menu of that.
    void onContextMenu(QContextMenuEvent* event);
    // The pointer left the canvas: no table is under it any more.
    void onLeave();
    // Consumes the key when it belongs to the canvas.
    bool onKeyDown(QKeyEvent* event);

    // ---- selection -------------------------------------------------------------------
    const SelectionState& selection() const { return selection_; }
    void setSelection(const SelectionState& selection);
    void focusCell(core::EntityId tableId, int row, int col);
    void focusObject(core::EntityId objectId);
    void selectAll();
    void clearSelection();

    // ---- the selection, through commands ----------------------------------------------
    void deleteSelection();
    void mergeSelection();
    void unmergeSelection();

    // ---- editing ----------------------------------------------------------------------
    bool isEditing() const;
    void finishEditing(bool commit);
    // Selection repair after one unit of work: a removed table or row drops
    // out of the selection; inserted rows inside the selection grow it.
    void repairAfterEvents(const std::vector<core::DocumentChangeEvent>& events);
    // Floating editors follow the viewport (scroll, zoom).
    void repositionEditors();

    // ---- column formulas --------------------------------------------------------------
    // A formula is a property of the column (doc 04 section 2.1): there is no
    // formula of a single cell to edit. These take the column *col* of the
    // table *tableId*, by position.
    // Opens the floating column formula editor, computing its preview for the
    // data row *row* (the first data row when *row* is not one). *typed* is
    // formula text the user already typed, in place of what the column has.
    void editColumnFormula(core::EntityId tableId, int col, int row = -1, const QString& typed = {});
    // Makes the column a data column again.
    void clearColumnFormula(core::EntityId tableId, int col);
    // Replaces the yes/no dialog of the editor — the one asking whether a
    // column that holds typed data may become a formula column.
    void setConfirmationHandler(std::function<bool(const QString& title, const QString& text)> handler)
    {
        confirm_ = std::move(handler);
    }

signals:
    void selectionChanged(const SelectionState& selection);
    void editStateChanged(bool editing);
    void messageRaised(const QString& text);
    void contextMenuRequested();
    // A programmatic focus lands on another sheet: the area shows it first.
    void sheetSwitchRequested(core::EntityId sheetId);

private:
    // What a press grabbed; fields are used by the states that need them.
    struct Drag {
        QPointF startScene;
        QPointF lastScene;
        core::EntityId tableId = core::kInvalidId;
        TableGraphicsItem* item = nullptr;
        bool moved = false;
        // SelectingCells / SelectingAxis / AutofillDragging
        int anchorRow = 0;
        int anchorCol = 0;
        bool isRowAxis = false;
        // objects
        std::vector<core::EntityId> objectIds;
        std::vector<core::Rect> originalBounds;
        double originalRotation = 0.0;
        CanvasObjectItem* grabbedItem = nullptr;
        CanvasObjectItem::Handle handle = CanvasObjectItem::Handle::None;
        core::Rect resizedBounds;
        double finalRotation = 0.0;
        // ResizingAxis / ReorderingAxis
        bool isRow = false;
        int axisIndex = -1;
        double originalSize = 0.0;
        double finalSize = 0.0;
        int insertPos = -1;
        // HandleDragging
        bool addRows = false;
        bool addCols = false;
        int addCount = 0;
        // MovingTable
        QPointF itemStartPos;
        // AutofillDragging
        CellRange seed{0, 0, 0, 0};
        CellRange filled{0, 0, 0, 0};
        // PickingFormulaRef
        TableGraphicsItem* pickItem = nullptr;
        // A column strip was pressed rather than a cell: the pick is a
        // column (or several, when the pointer moves on), from pickCol to
        // anchorCol.
        bool pickColumn = false;
        int pickCol = -1;
        // SliderDragging
        core::EntityId sliderTable = core::kInvalidId;
        int sliderRow = -1;
        int sliderCol = -1;
        double sliderOriginal = 0.0;
        double sliderValue = 0.0;
    };

    struct Pick {
        TableGraphicsItem* table = nullptr;
        CanvasObjectItem* object = nullptr;
        TableGraphicsItem::Hit hit;
        QPointF scenePos;
    };

    // ---- hover --------------------------------------------------------------------------
    // The table whose frame holds *viewportPos* shows its tabs, and only that
    // table does (the tabs of the row and column numbers come with the
    // pointer, doc 01 section 4.2).
    void updateHover(const QPointF& viewportPos);
    void setHoveredTable(TableGraphicsItem* target);
    // A mouse event of the viewport puts the pointer on the canvas, a Leave
    // takes it off: a scroll or zoom only moves the scene under a pointer
    // that is there.
    bool pointerInside_ = false;

    // ---- helpers ------------------------------------------------------------------------
    Pick pickAt(const QPointF& viewportPos) const;
    core::CellKey cellKeyOf(const TableGraphicsItem* item, int row, int col) const;
    core::CellFormat formatOf(const core::CellKey& key) const;
    QRectF cellViewportRect(const TableGraphicsItem* item, int row, int col) const;
    void refreshScene();
    void emitSelection();
    void setCellSelection(int anchorRow, int anchorCol, int row, int col);
    // Moves the current cell; *wrap* rolls over to the next / previous row and
    // appends a row when Tab leaves the last cell.
    void moveCurrent(int rowDelta, int colDelta, bool extend, bool wrap);

    void handleObjectPress(const Pick& pick, Qt::KeyboardModifiers modifiers);
    void handleTablePress(const Pick& pick, Qt::KeyboardModifiers modifiers, const QPointF& viewportPos);
    void handleControlPress(const Pick& pick, const QPointF& viewportPos);
    // Clamps *row*/*col* into the grid; returns false for an empty grid.
    static bool clampCell(const TableGraphicsItem* item, int& row, int& col);

    // ---- editing ------------------------------------------------------------------------
    enum class EditTarget { None, Cell, TextBox };
    void ensureInlineEditor();
    void ensureFormulaEditor();
    void startCellEdit(int row, int col, const QString& initial, bool selectAllText);
    // The column formula editor for the column of the cell (row, col) of the
    // active table; *typed* is formula text in place of the column's own.
    void startFormulaEdit(int row, int col, const QString& typed);
    void startTextBoxEdit(CanvasObjectItem* item);
    void startTitleEdit(TableGraphicsItem* item);
    void commitInlineText(const QString& text);
    void commitTextBoxText(const QString& text);
    // Stores *source* as the formula of the column — an empty one clears it —
    // asking first when the column holds typed data the formula replaces.
    void storeColumnFormula(const core::ColumnKey& column, const QString& source);
    // Where the column formula editor opens on the viewport.
    QRectF formulaAnchor() const;
    void closeInline();
    void closeFormula();
    void setEditingState(bool editing);

    // ---- drags --------------------------------------------------------------------------
    void finishObjectDrag(bool commit);
    std::vector<QLineF> smartGuideLines(const std::vector<double>& vertical, const std::vector<double>& horizontal) const;
    void performAutofill(const CellRange& seed, const CellRange& filled);

    app::DocumentSession& session_;
    CanvasView& view_;
    State state_ = State::Idle;
    SelectionState selection_;
    Drag drag_;
    EditTarget editTarget_ = EditTarget::None;
    core::EntityId editTableId_ = core::kInvalidId;
    int editRow_ = -1;
    int editCol_ = -1;
    core::EntityId editObjectId_ = core::kInvalidId;
    core::EntityId titleEditId_ = core::kInvalidId;
    bool titleActive_ = false;
    std::vector<ReferenceHighlight> highlights_;
    // Asks the user a yes/no question: a message box unless replaced.
    std::function<bool(const QString& title, const QString& text)> confirm_;

    InlineCellEditor* inline_ = nullptr;
    FormulaPopupEditor* formula_ = nullptr;
    class TitleEditor;
    TitleEditor* title_ = nullptr;
};

} // namespace ousia::ui
