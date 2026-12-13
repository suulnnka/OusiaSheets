#pragma once

#include "core/model/Document.h"
#include "ui/Selection.h"

#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>

#include <memory>
#include <QWidget>

#include <vector>

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// The canvas area of the window: the sheet tabs on top, the canvas of the
// active sheet in the middle (a free canvas with every object of the sheet,
// doc 02 section 3) and the summary bar below. Tool pages — the JS function
// library, the SQL workbench — take the place of the canvas while they are
// shown.
//
// This is the one class the rest of the window talks to. The scene, the view,
// the interaction state machine and the cell editors behind it are private
// to this area. Every change goes through the session's commands.
class CanvasArea : public QWidget {
    Q_OBJECT

public:
    explicit CanvasArea(app::DocumentSession& session, QWidget* parent = nullptr);
    ~CanvasArea() override;

    // ---- state -------------------------------------------------------------------------
    const SelectionState& selection() const;
    // The sheet on the canvas; kInvalidId while a tool page is shown.
    core::EntityId currentSheet() const;
    // The tool page being shown, -1 while a sheet is.
    int currentTool() const;
    int zoomPercent() const;
    // A cell editor (inline or formula) is open.
    bool isEditing() const;

    // ---- navigation --------------------------------------------------------------------
    // Shows a sheet on the canvas.
    void showSheet(core::EntityId sheetId);
    // Adds a page after the sheet tabs; the area does not own *page* beyond
    // reparenting it.
    void addToolPage(const QString& title, QWidget* page);
    void showTool(int index);
    // Replaces the selection and makes sure the current cell or object is on screen.
    void setSelection(const SelectionState& selection);
    // Scrolls to the object and selects it as a whole.
    void focusObject(core::EntityId objectId);
    // Scrolls to a cell and makes it the current cell, keeping a cell selection when there is one.
    void focusCell(core::EntityId tableId, int row, int col);

    // Scene coordinates of the centre of the viewport.
    QPointF viewportCenter() const;
    QRectF visibleSceneRect() const;
    // A place near the middle of the viewport for a new object of *size*
    // that does not cover an existing one.
    QPointF freePosition(const QSizeF& size) const;

    // ---- zoom ---------------------------------------------------------------------------
    // 25 to 400 percent, anchored at the centre of the viewport.
    void setZoomPercent(int percent);
    void zoomIn();
    void zoomOut();
    // Everything on the sheet fills the view.
    void zoomToFit();

    // ---- the selection, through commands -------------------------------------------------
    // Stores *text* in a cell the way typing it there would: a value. False
    // when the session refused it — a data row of a formula column, whose
    // value the column's formula computes.
    bool commitCellText(core::EntityId tableId, int row, int col, const QString& text);
    // Every cell of the active table.
    void selectAll();
    // Empties the selected cells (styles stay) or removes the selected objects.
    void deleteSelection();
    void mergeSelection();
    void unmergeSelection();

    // Ends an edit in progress: keeps the text when *commit*, drops it otherwise. Does nothing otherwise.
    void finishEditing(bool commit);

    // ---- column formulas -----------------------------------------------------------------
    // A formula is a property of the column (doc 04 section 2.1). Opens the
    // floating editor for the formula of column *col* of the table *tableId*;
    // its preview computes the data row *row* (the first one when *row* is
    // not a data row).
    void editColumnFormula(core::EntityId tableId, int col, int row = -1);
    // Makes the column a data column again.
    void clearColumnFormula(core::EntityId tableId, int col);

signals:
    void selectionChanged(const SelectionState& selection);
    void currentSheetChanged(core::EntityId sheetId);
    // A tool page replaced the canvas (-1) or was shown (its index).
    void toolShown(int index);
    void zoomChanged(int percent);
    void editStateChanged(bool editing);
    // Something the user should see.
    void messageRaised(const QString& text);
    // The user asked for a sheet to be renamed, duplicated, exported or deleted (tab bar), or for a new one.
    void sheetRenamed(core::EntityId sheetId, const QString& name);
    void sheetDeleteRequested(core::EntityId sheetId);
    void sheetDuplicateRequested(core::EntityId sheetId);
    void sheetExportRequested(core::EntityId sheetId, bool asPdf);
    void newSheetRequested();
    // The canvas was right-clicked: what is under the cursor is selected; a menu may follow.
    void contextMenuRequested();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ousia::ui
