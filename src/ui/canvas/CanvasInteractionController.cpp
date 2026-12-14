// The interaction state machine (doc 02 section 3.3): one State, the four
// input handlers, and every command the input produces. The floating editors
// are children of the view's viewport and live in viewport coordinates.
#include "ui/canvas/CanvasInteractionController.h"

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "core/layout/Autofill.h"
#include "core/layout/SmartGuideSolver.h"
#include "core/model/Cell.h"
#include "core/model/CanvasObject.h"
#include "core/model/Sheet.h"
#include "core/model/Table.h"
#include "core/util/ColumnLabel.h"
#include "core/util/Text.h"
#include "formula/transpiler/FormulaCompiler.h"
#include "ui/canvas/CanvasScene.h"
#include "ui/canvas/CanvasView.h"
#include "ui/canvas/CellInput.h"
#include "ui/canvas/FormulaPopupEditor.h"
#include "ui/canvas/InlineCellEditor.h"
#include "ui/Theme.h"

#include <QContextMenuEvent>
#include <QCursor>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>

namespace ousia::ui {

using State = CanvasInteractionController::State;

namespace {

// What the user is told when trying to type into a cell a column formula computes.
constexpr const char* const kComputedCellMessage = "公式列的数据行是计算结果，不能直接修改；请编辑该列的公式";

// Geometry of the cell controls inside a cell, mirroring the painter of
// TableGraphicsItem (the helpers there are file-local).
constexpr double kCheckboxSize = 16.0;
constexpr int kStarCount = 5;
constexpr double kStarSize = 12.0;
constexpr double kStarGap = 2.0;
constexpr double kSliderTrackHeight = 4.0;
constexpr double kSliderInset = 8.0;
constexpr double kMinAxisSize = 20.0;
constexpr double kSnapTolerance = 5.0;
constexpr double kAutofillHandleRadius = 9.0;

QRectF starsRectIn(const QRectF& cell)
{
    const double width = kStarCount * kStarSize + (kStarCount - 1) * kStarGap;
    return QRectF(cell.left() + (cell.width() - width) / 2.0, cell.top() + (cell.height() - kStarSize) / 2.0, width,
        kStarSize);
}

QRectF sliderTrackRectIn(const QRectF& cell)
{
    return QRectF(cell.left() + kSliderInset, cell.top() + (cell.height() - kSliderTrackHeight) / 2.0,
        std::max(4.0, cell.width() - 2.0 * kSliderInset), kSliderTrackHeight);
}

int positiveMod(int value, int modulus)
{
    if (modulus <= 0) {
        return 0;
    }
    const int rest = value % modulus;
    return rest < 0 ? rest + modulus : rest;
}

bool contains(const std::vector<core::EntityId>& ids, core::EntityId id)
{
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// Whether a press grabbed something and has not let go of it yet. The table
// under the pointer keeps its tabs meanwhile: a drag that leaves the table
// must not pull them away from what is being dragged.
bool isDragging(State state)
{
    switch (state) {
    case State::Idle:
    case State::EditingText:
    case State::EditingFormula:
    case State::PickingFormulaRef:
    case State::Panning:
        return false;
    default:
        return true;
    }
}

} // namespace

// The inline editor for the table title (double-click on the name).
class CanvasInteractionController::TitleEditor : public QLineEdit {
public:
    explicit TitleEditor(QWidget* parent)
        : QLineEdit(parent)
    {
        setObjectName("tableTitleEditor");
    }

protected:
    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->key() == Qt::Key_Escape) {
            cancelled_ = true;
            hide();
            event->accept();
            return;
        }
        QLineEdit::keyPressEvent(event);
    }

public:
    bool cancelled_ = false;
};

CanvasInteractionController::CanvasInteractionController(app::DocumentSession& session, CanvasView& view)
    : QObject(&view)
    , session_(session)
    , view_(view)
{
    connect(&view_, &CanvasView::viewportMoved, this, &CanvasInteractionController::repositionEditors);
    confirm_ = [this](const QString& title, const QString& text) {
        return QMessageBox::question(view_.viewport(), title, text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            == QMessageBox::Yes;
    };
}

CanvasInteractionController::~CanvasInteractionController() = default;

CanvasScene* CanvasInteractionController::scene() const
{
    return qobject_cast<CanvasScene*>(view_.scene());
}

// ---- small helpers ---------------------------------------------------------------------------

core::CellKey CanvasInteractionController::cellKeyOf(const TableGraphicsItem* item, int row, int col) const
{
    return core::CellKey{item->grid().id(), item->grid().rowIdAt(row), item->grid().colIdAt(col)};
}

core::CellFormat CanvasInteractionController::formatOf(const core::CellKey& key) const
{
    const core::Table* table = session_.model().tableById(key.tableId);
    if (table == nullptr) {
        return {};
    }
    if (const core::Cell* cell = table->cell(key.rowId, key.colId); cell != nullptr && cell->formatId != 0) {
        if (const core::CellFormat* format = session_.model().formats().find(cell->formatId)) {
            return *format;
        }
    }
    return {};
}

QRectF CanvasInteractionController::cellViewportRect(const TableGraphicsItem* item, int row, int col) const
{
    const QRectF sceneRect = item->mapRectToScene(item->cellRect(row, col));
    return view_.mapFromScene(sceneRect).boundingRect();
}

CanvasInteractionController::Pick CanvasInteractionController::pickAt(const QPointF& viewportPos) const
{
    Pick pick;
    CanvasScene* current = scene();
    if (current == nullptr) {
        return pick;
    }
    pick.scenePos = view_.mapToScene(viewportPos.toPoint());
    const QList<QGraphicsItem*> found = current->items(pick.scenePos, Qt::IntersectsItemShape, Qt::DescendingOrder);
    for (QGraphicsItem* item : found) {
        if (auto* table = dynamic_cast<TableGraphicsItem*>(item)) {
            pick.table = table;
            pick.hit = table->hitTest(table->mapFromScene(pick.scenePos),
                table->mapRectFromScene(view_.visibleSceneRect()));
            return pick;
        }
        if (auto* object = dynamic_cast<CanvasObjectItem*>(item)) {
            pick.object = object;
            return pick;
        }
    }
    return pick;
}

bool CanvasInteractionController::clampCell(const TableGraphicsItem* item, int& row, int& col)
{
    if (item->grid().rowCount() <= 0 || item->grid().colCount() <= 0) {
        row = -1;
        col = -1;
        return false;
    }
    row = std::clamp(row, 0, item->grid().rowCount() - 1);
    col = std::clamp(col, 0, item->grid().colCount() - 1);
    return true;
}

void CanvasInteractionController::refreshScene()
{
    if (CanvasScene* current = scene()) {
        current->showSelection(selection_);
    }
}

void CanvasInteractionController::emitSelection()
{
    refreshScene();
    emit selectionChanged(selection_);
}

// ---- hover -------------------------------------------------------------------------------
// The tabs with the column letters and row numbers are part of the table they
// name, detached from it, and show while the pointer is over the table (doc 01
// section 4.2) — over its cells as much as over the band the tabs occupy.

void CanvasInteractionController::setHoveredTable(TableGraphicsItem* target)
{
    if (CanvasScene* current = scene()) {
        for (QGraphicsItem* item : current->documentItems()) {
            if (auto* table = dynamic_cast<TableGraphicsItem*>(item)) {
                table->setHovered(table == target);
            }
        }
    }
}

void CanvasInteractionController::updateHover(const QPointF& viewportPos)
{
    TableGraphicsItem* target = nullptr;
    if (CanvasScene* current = scene()) {
        const QPointF scenePos = view_.mapToScene(viewportPos.toPoint());
        // The topmost table whose frame holds the pointer; one that lies under
        // another object is not hovered.
        for (QGraphicsItem* item : current->items(scenePos, Qt::IntersectsItemShape, Qt::DescendingOrder)) {
            if (auto* table = dynamic_cast<TableGraphicsItem*>(item)) {
                target = table;
                break;
            }
            if (dynamic_cast<CanvasObjectItem*>(item) != nullptr) {
                break;
            }
        }
    }
    setHoveredTable(target);
}

void CanvasInteractionController::onLeave()
{
    pointerInside_ = false;
    setHoveredTable(nullptr);
}

void CanvasInteractionController::setCellSelection(int anchorRow, int anchorCol, int row, int col)
{
    selection_.anchorRow = anchorRow;
    selection_.anchorCol = anchorCol;
    selection_.currentRow = row;
    selection_.currentCol = col;
    selection_.cells = CellRange{std::min(anchorRow, row), std::min(anchorCol, col), std::max(anchorRow, row),
        std::max(anchorCol, col)};
}

void CanvasInteractionController::clearSelection()
{
    selection_.clear();
    if (CanvasScene* current = scene()) {
        current->showReferenceHighlights({});
    }
    emitSelection();
}

// ---- selection -------------------------------------------------------------------------------

void CanvasInteractionController::setSelection(const SelectionState& selection)
{
    selection_ = selection;
    if (selection_.isCellSelection()) {
        selection_.cells = selection_.cells->normalized();
    }
    emitSelection();
    if (selection_.hasTableFocus()) {
        if (scene() == nullptr) {
            return;
        }
        if (const TableGraphicsItem* item = scene()->tableItem(selection_.activeTable); item != nullptr) {
            view_.showSceneRect(item->mapRectToScene(item->cellRect(selection_.currentRow, selection_.currentCol)));
        }
    } else if (scene() != nullptr) {
        for (const core::EntityId id : selection_.objects) {
            if (QGraphicsItem* item = scene()->itemFor(id)) {
                view_.showSceneRect(item->sceneBoundingRect());
            }
        }
    }
}

void CanvasInteractionController::focusCell(core::EntityId tableId, int row, int col)
{
    const core::CanvasObject* object = session_.model().objectById(tableId);
    if (object == nullptr) {
        return;
    }
    // The canvas shows the sheet of the table first.
    if (scene() == nullptr || scene()->sheetId() != object->sheetId()) {
        emit sheetSwitchRequested(object->sheetId());
    }
    const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(tableId) : nullptr;
    if (item == nullptr) {
        return;
    }
    if (!clampCell(item, row, col)) {
        return;
    }
    if (selection_.isCellSelection() && selection_.activeTable == tableId) {
        // Keep the range: the anchor stays, the current cell moves.
        setCellSelection(selection_.anchorRow, selection_.anchorCol, row, col);
    } else {
        setCellSelection(row, col, row, col);
    }
    selection_.activeTable = tableId;
    selection_.objects.clear();
    emitSelection();
    view_.showSceneRect(item->mapRectToScene(item->cellRect(row, col)));
}

void CanvasInteractionController::focusObject(core::EntityId objectId)
{
    const core::CanvasObject* object = session_.model().objectById(objectId);
    if (object == nullptr) {
        return;
    }
    if (scene() == nullptr || scene()->sheetId() != object->sheetId()) {
        emit sheetSwitchRequested(object->sheetId());
    }
    QGraphicsItem* item = scene() != nullptr ? scene()->itemFor(objectId) : nullptr;
    if (item == nullptr) {
        return;
    }
    selection_.clear();
    selection_.objects = {objectId};
    emitSelection();
    view_.showSceneRect(item->sceneBoundingRect());
}

void CanvasInteractionController::selectAll()
{
    const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(selection_.activeTable) : nullptr;
    if (item == nullptr && scene() != nullptr) {
        // No active table yet: take the first table of the sheet.
        for (QGraphicsItem* candidate : scene()->documentItems()) {
            if (auto* table = dynamic_cast<TableGraphicsItem*>(candidate)) {
                selection_.activeTable = table->id();
                item = table;
                break;
            }
        }
    }
    if (item == nullptr) {
        return;
    }
    const int lastRow = item->grid().rowCount() - 1;
    const int lastCol = item->grid().colCount() - 1;
    if (lastRow < 0 || lastCol < 0) {
        return;
    }
    setCellSelection(0, 0, lastRow, lastCol);
    emitSelection();
}

void CanvasInteractionController::deleteSelection()
{
    if (selection_.isCellSelection()) {
        const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(selection_.activeTable) : nullptr;
        if (item == nullptr) {
            return;
        }
        const CellRange range = selection_.cells->normalized();
        std::vector<std::pair<core::CellKey, core::CellValue>> cells;
        for (int row = range.row1; row <= range.row2; ++row) {
            for (int col = range.col1; col <= range.col2; ++col) {
                cells.emplace_back(cellKeyOf(item, row, col), core::CellValue{});
            }
        }
        session_.execute(std::make_unique<app::EditCellsCommand>(std::move(cells)));
        return;
    }
    if (!selection_.objects.empty()) {
        session_.execute(std::make_unique<app::RemoveObjectsCommand>(selection_.objects));
        selection_.objects.clear();
        emitSelection();
    }
}

void CanvasInteractionController::mergeSelection()
{
    if (!selection_.isCellSelection() || selection_.cells->isSingleCell()) {
        emit messageRaised(QStringLiteral("请先选择多个单元格"));
        return;
    }
    const CellRange range = selection_.cells->normalized();
    session_.execute(std::make_unique<app::MergeCellsCommand>(selection_.activeTable, range.row1, range.col1, range.row2,
        range.col2));
}

void CanvasInteractionController::unmergeSelection()
{
    if (!selection_.isCellSelection()) {
        return;
    }
    const core::Table* table = session_.model().tableById(selection_.activeTable);
    if (table == nullptr) {
        return;
    }
    const CellRange range = selection_.cells->normalized();
    std::vector<core::EntityId> ids;
    for (const core::MergedRange& merged : table->mergedRanges) {
        const int startRow = table->rowPos(merged.startRowId);
        const int startCol = table->colPos(merged.startColId);
        const int endRow = table->rowPos(merged.endRowId);
        const int endCol = table->colPos(merged.endColId);
        if (startRow < 0 || startCol < 0 || endRow < 0 || endCol < 0) {
            continue;
        }
        const bool intersects
            = startRow <= range.row2 && endRow >= range.row1 && startCol <= range.col2 && endCol >= range.col1;
        if (intersects) {
            ids.push_back(merged.id);
        }
    }
    if (!ids.empty()) {
        session_.execute(std::make_unique<app::UnmergeCellsCommand>(selection_.activeTable, std::move(ids)));
    }
}

// ---- selection repair ------------------------------------------------------------------------

void CanvasInteractionController::repairAfterEvents(const std::vector<core::DocumentChangeEvent>& events)
{
    bool changed = false;
    // Selected objects that no longer exist drop out.
    auto dropDeadObjects = [this, &changed] {
        for (auto it = selection_.objects.begin(); it != selection_.objects.end();) {
            if (session_.model().objectById(*it) == nullptr) {
                it = selection_.objects.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        // A removed table drops the whole cell selection out.
        if (selection_.hasTableFocus() && session_.model().gridById(selection_.activeTable) == nullptr) {
            selection_.clear();
            changed = true;
        }
    };

    for (const core::DocumentChangeEvent& event : events) {
        switch (event.kind) {
        case core::DocumentChangeEvent::Kind::DocumentReloaded:
            selection_.clear();
            changed = true;
            break;
        case core::DocumentChangeEvent::Kind::ObjectRemoved:
        case core::DocumentChangeEvent::Kind::ObjectChanged:
            dropDeadObjects();
            break;
        case core::DocumentChangeEvent::Kind::RowsChanged:
        case core::DocumentChangeEvent::Kind::RowsRemoved:
        case core::DocumentChangeEvent::Kind::ColsChanged:
        case core::DocumentChangeEvent::Kind::ColsRemoved: {
            if (selection_.activeTable != event.objectId || !selection_.cells.has_value()) {
                break;
            }
            const core::Grid* grid = session_.model().gridById(event.objectId);
            if (grid == nullptr) {
                selection_.clear();
                changed = true;
                break;
            }
            const int rowTotal = grid->rowCount();
            const int colTotal = grid->colCount();
            bool grew = false;
            // Only rows new to the table grow the selection; a record event
            // may name every row (the table was renumbered).
            if (event.kind == core::DocumentChangeEvent::Kind::RowsChanged && !event.rowIds.empty()
                && event.rowChange == core::DocumentChangeEvent::RowChange::Inserted) {
                // The inserted rows are contiguous: find where they went.
                int first = rowTotal;
                for (const core::EntityId rowId : event.rowIds) {
                    const int pos = grid->rowPos(rowId);
                    if (pos >= 0) {
                        first = std::min(first, pos);
                    }
                }
                const int count = static_cast<int>(event.rowIds.size());
                if (first <= selection_.cells->row2) {
                    selection_.cells->row2 += count;
                    if (first <= selection_.cells->row1) {
                        selection_.cells->row1 += count;
                    }
                    if (selection_.anchorRow >= first) {
                        selection_.anchorRow += count;
                    }
                    if (selection_.currentRow >= first) {
                        selection_.currentRow += count;
                    }
                    grew = true;
                }
            } else if (event.kind == core::DocumentChangeEvent::Kind::ColsChanged && !event.colIds.empty()
                && event.colChange == core::DocumentChangeEvent::ColumnChange::Inserted) {
                int first = colTotal;
                for (const core::EntityId colId : event.colIds) {
                    const int pos = grid->colPos(colId);
                    if (pos >= 0) {
                        first = std::min(first, pos);
                    }
                }
                const int count = static_cast<int>(event.colIds.size());
                if (first <= selection_.cells->col2) {
                    selection_.cells->col2 += count;
                    if (first <= selection_.cells->col1) {
                        selection_.cells->col1 += count;
                    }
                    if (selection_.anchorCol >= first) {
                        selection_.anchorCol += count;
                    }
                    if (selection_.currentCol >= first) {
                        selection_.currentCol += count;
                    }
                    grew = true;
                }
            }
            if (grew) {
                changed = true;
            } else if (event.kind == core::DocumentChangeEvent::Kind::RowsRemoved
                || event.kind == core::DocumentChangeEvent::Kind::ColsRemoved) {
                // Removed rows or columns: clamp the selection back into the grid.
                if (rowTotal <= 0 || colTotal <= 0) {
                    selection_.clear();
                    changed = true;
                    break;
                }
                selection_.cells->row1 = std::clamp(selection_.cells->row1, 0, rowTotal - 1);
                selection_.cells->row2 = std::clamp(selection_.cells->row2, 0, rowTotal - 1);
                selection_.cells->col1 = std::clamp(selection_.cells->col1, 0, colTotal - 1);
                selection_.cells->col2 = std::clamp(selection_.cells->col2, 0, colTotal - 1);
                selection_.anchorRow = std::clamp(selection_.anchorRow, 0, rowTotal - 1);
                selection_.anchorCol = std::clamp(selection_.anchorCol, 0, colTotal - 1);
                selection_.currentRow = std::clamp(selection_.currentRow, 0, rowTotal - 1);
                selection_.currentCol = std::clamp(selection_.currentCol, 0, colTotal - 1);
                changed = true;
            }
            break;
        }
        default:
            break;
        }
    }
    if (changed) {
        emitSelection();
    }
}

// ---- editing state ---------------------------------------------------------------------------

bool CanvasInteractionController::isEditing() const
{
    return (inline_ != nullptr && inline_->isEditing()) || (formula_ != nullptr && formula_->isEditing())
        || (title_ != nullptr && title_->isVisible());
}

void CanvasInteractionController::setEditingState(bool editing)
{
    emit editStateChanged(editing);
}

void CanvasInteractionController::closeInline()
{
    if (inline_ != nullptr) {
        inline_->close();
    }
    if (state_ == State::EditingText) {
        state_ = State::Idle;
    }
    if (editTarget_ != EditTarget::None) {
        editTarget_ = EditTarget::None;
        setEditingState(false);
    }
}

void CanvasInteractionController::closeFormula()
{
    if (formula_ != nullptr) {
        formula_->close();
    }
    highlights_.clear();
    if (CanvasScene* current = scene()) {
        current->showReferenceHighlights({});
    }
    if (state_ == State::EditingFormula || state_ == State::PickingFormulaRef) {
        state_ = State::Idle;
    }
    if (editTarget_ != EditTarget::None) {
        editTarget_ = EditTarget::None;
        setEditingState(false);
    }
}

void CanvasInteractionController::finishEditing(bool commit)
{
    if (title_ != nullptr && title_->isVisible()) {
        title_->cancelled_ = !commit;
        title_->hide();
        titleActive_ = false;
    }
    if (inline_ != nullptr && inline_->isEditing()) {
        const QString text = inline_->text();
        if (commit) {
            commitInlineText(text);
        } else {
            closeInline();
        }
    }
    if (formula_ != nullptr && formula_->isEditing()) {
        if (commit) {
            const core::ColumnKey column = formula_->column();
            const QString source = formula_->source();
            storeColumnFormula(column, source);
        }
        closeFormula();
    }
}

void CanvasInteractionController::ensureInlineEditor()
{
    if (inline_ != nullptr) {
        return;
    }
    inline_ = new InlineCellEditor(view_.viewport());
    connect(inline_, &InlineCellEditor::committed, this, [this](const QString& text) { commitInlineText(text); });
    connect(inline_, &InlineCellEditor::cancelled, this, [this] { closeInline(); });
    connect(inline_, &InlineCellEditor::textEdited, this, [this](const QString& text) {
        // "=" as the first character switches to the column formula editor
        // (doc 01 section 5). Deferred so that open() can finish first.
        if (editTarget_ == EditTarget::Cell && text == QStringLiteral("=")
            && (formula_ == nullptr || !formula_->isEditing())) {
            const int row = editRow_;
            const int col = editCol_;
            QTimer::singleShot(0, this, [this, row, col] {
                if (editTarget_ == EditTarget::Cell && (formula_ == nullptr || !formula_->isEditing())) {
                    // Whatever was typed after the "=" belongs to the formula.
                    QString typed;
                    if (inline_ != nullptr && inline_->isEditing() && editRow_ == row && editCol_ == col) {
                        typed = inline_->text();
                        if (typed.startsWith(QLatin1Char('='))) {
                            typed = typed.mid(1);
                        }
                    }
                    startFormulaEdit(row, col, typed);
                }
            });
        }
    });
    connect(inline_, &InlineCellEditor::moveRequested, this,
        [this](int rowDelta, int colDelta) { moveCurrent(rowDelta, colDelta, /*extend=*/false, colDelta != 0); });
}

void CanvasInteractionController::startCellEdit(int row, int col, const QString& initial, bool selectAllText)
{
    const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(selection_.activeTable) : nullptr;
    if (item == nullptr || item->table() == nullptr) {
        return; // query tables are read-only
    }
    if (!clampCell(item, row, col)) {
        return;
    }
    if (item->grid().isComputed(row, col)) {
        // The data rows of a formula column are computed: what there is to
        // edit is the formula of the column.
        startFormulaEdit(row, col, QString());
        return;
    }
    if (formula_ != nullptr && formula_->isEditing()) {
        closeFormula();
    }
    ensureInlineEditor();
    editTarget_ = EditTarget::Cell;
    editTableId_ = item->id();
    editRow_ = row;
    editCol_ = col;
    state_ = State::EditingText;
    setEditingState(true);

    static const core::Cell blank;
    const core::CellKey key = cellKeyOf(item, row, col);
    const core::Cell* cell = item->table()->cell(key.rowId, key.colId);
    const core::Cell& cellRef = cell != nullptr ? *cell : blank;
    const QString text = initial.isEmpty() ? QString::fromStdString(editableText(session_.model(), cellRef)) : initial;
    inline_->open(cellViewportRect(item, row, col), text, view_.transform().m11(), selectAllText);
}

void CanvasInteractionController::startFormulaEdit(int row, int col, const QString& typed)
{
    const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(selection_.activeTable) : nullptr;
    if (item == nullptr) {
        return;
    }
    editColumnFormula(item->id(), col, row, typed);
}

void CanvasInteractionController::editColumnFormula(core::EntityId tableId, int col, int row, const QString& typed)
{
    const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(tableId) : nullptr;
    const core::Table* table = item != nullptr ? item->table() : nullptr;
    // Query tables are laid out by the query: no column of theirs has a formula.
    if (table == nullptr || col < 0 || col >= table->colCount()) {
        return;
    }
    // The preview needs a data row; anything else leaves the choice to the editor.
    if (row < 0 || row >= table->rowCount() || !table->isBodyRow(row)) {
        row = -1;
    }
    editTarget_ = EditTarget::Cell;
    editTableId_ = tableId;
    editRow_ = row;
    editCol_ = col;
    if (inline_ != nullptr) {
        inline_->close();
    }
    ensureFormulaEditor();

    // The selection shows what is being edited: the cell of the preview row,
    // or the whole column.
    selection_.activeTable = tableId;
    selection_.objects.clear();
    if (row >= 0) {
        setCellSelection(row, col, row, col);
    } else {
        setCellSelection(0, col, table->rowCount() - 1, col);
    }
    emitSelection();
    state_ = State::EditingFormula;
    setEditingState(true);

    // What the user typed so far stands in for the formula the column has.
    const core::Table::Column* column = table->column(table->colIdAt(col));
    const QString stored = QString::fromStdString(column != nullptr ? column->formulaSource : std::string());
    formula_->setZoom(view_.transform().m11());
    formula_->open(core::ColumnKey{tableId, table->colIdAt(col)}, row, formulaAnchor(), !typed.isEmpty() ? typed : stored);
}

void CanvasInteractionController::ensureFormulaEditor()
{
    if (formula_ != nullptr) {
        return;
    }
    formula_ = new FormulaPopupEditor(session_, view_.viewport());
    connect(formula_, &FormulaPopupEditor::committed, this, [this](const QString& source) {
        const core::ColumnKey column = formula_->column();
        storeColumnFormula(column, source);
        closeFormula();
    });
    connect(formula_, &FormulaPopupEditor::cleared, this, [this] {
        const core::ColumnKey column = formula_->column();
        closeFormula();
        clearColumnFormula(column.tableId, formula_->where().colPos);
    });
    connect(formula_, &FormulaPopupEditor::cancelled, this, [this] { closeFormula(); });
    connect(formula_, &FormulaPopupEditor::referencesChanged, this,
        [this](const std::vector<ReferenceHighlight>& refs) {
            highlights_ = refs;
            if (CanvasScene* current = scene()) {
                current->showReferenceHighlights(refs);
            }
        });
    connect(formula_, &FormulaPopupEditor::referenceActivated, this, [this](int slot) {
        for (ReferenceHighlight& highlight : highlights_) {
            highlight.active = highlight.slot == slot;
        }
        if (CanvasScene* current = scene()) {
            current->showReferenceHighlights(highlights_);
        }
    });
}

void CanvasInteractionController::clearColumnFormula(core::EntityId tableId, int col)
{
    const core::Table* table = session_.model().tableById(tableId);
    if (table == nullptr || col < 0 || col >= table->colCount()) {
        return;
    }
    const core::ColumnKey column{tableId, table->colIdAt(col)};
    const core::Table::Column* edited = table->column(column.colId);
    if (edited != nullptr && edited->isFormula()) {
        session_.execute(std::make_unique<app::SetColumnFormulaCommand>(column, std::string()));
    }
}

void CanvasInteractionController::storeColumnFormula(const core::ColumnKey& column, const QString& source)
{
    const core::Table* table = session_.model().tableById(column.tableId);
    const core::Table::Column* edited = table != nullptr ? table->column(column.colId) : nullptr;
    if (edited == nullptr) {
        return;
    }
    const std::string text = core::trimCopy(source.toStdString());
    if (text.empty()) {
        // An empty formula is no formula: the column is a data column again.
        if (edited->isFormula()) {
            clearColumnFormula(column.tableId, table->colPos(column.colId));
        }
        return;
    }

    // From now on the data rows of the column show what the formula computes:
    // typed data has to go, so the user is asked first (doc 01 section 5).
    if (!edited->isFormula()) {
        const int colPos = table->colPos(column.colId);
        bool hasData = false;
        for (int row = table->firstBodyRow(); row < table->rowCount() - table->footerRows() && !hasData; ++row) {
            hasData = !table->valueAt(row, colPos).isEmpty();
        }
        if (hasData) {
            const QString title = QString::fromUtf8("转换为公式列");
            const QString message = QString::fromUtf8("“%1”列已有手动输入的数据。\n设置为公式列后，该列的数据行全部由公式计算，"
                                                      "现有数据将被清除（可以撤销）。\n是否继续？")
                                        .arg(QString::fromStdString(core::columnLabel(colPos)));
            if (!confirm_(title, message)) {
                return;
            }
        }
    }
    // A source that does not compile stays in the column and shows #SYNTAX!,
    // as the editor leaves it (doc 01 section 6).
    session_.execute(std::make_unique<app::SetColumnFormulaCommand>(column, text, /*allowInvalid=*/true));
}

QRectF CanvasInteractionController::formulaAnchor() const
{
    const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(editTableId_) : nullptr;
    if (item == nullptr) {
        return {};
    }
    // Under the cell the user was in; else under the strip cell of the column.
    const QRectF local = editRow_ >= 0 ? item->cellRect(editRow_, editCol_) : item->columnStripRect(editCol_);
    return view_.mapFromScene(item->mapRectToScene(local)).boundingRect();
}

void CanvasInteractionController::startTextBoxEdit(CanvasObjectItem* item)
{
    auto* textBox = dynamic_cast<core::TextBox*>(&item->object());
    if (textBox == nullptr || item->object().isLocked()) {
        return;
    }
    ensureInlineEditor();
    editTarget_ = EditTarget::TextBox;
    editObjectId_ = item->id();
    state_ = State::EditingText;
    setEditingState(true);
    const QRectF sceneRect = item->mapRectToScene(item->objectRect());
    inline_->open(view_.mapFromScene(sceneRect).boundingRect(), QString::fromStdString(textBox->text),
        view_.transform().m11(), false);
}

void CanvasInteractionController::startTitleEdit(TableGraphicsItem* item)
{
    if (item->table() == nullptr || !item->isActive()) {
        return;
    }
    if (title_ == nullptr) {
        title_ = new TitleEditor(view_.viewport());
        connect(title_, &QLineEdit::editingFinished, this, [this] {
            const bool cancelled = title_->cancelled_;
            const core::EntityId id = titleEditId_;
            const QString text = title_->text();
            title_->cancelled_ = false;
            title_->hide();
            titleActive_ = false;
            if (!cancelled && id != core::kInvalidId && !text.isEmpty()) {
                session_.execute(std::make_unique<app::RenameObjectCommand>(id, text.toStdString()));
            }
        });
    }
    title_->cancelled_ = false;
    titleEditId_ = item->id();
    titleActive_ = true;
    const QRectF sceneRect = item->mapRectToScene(item->titleRect());
    title_->setGeometry(view_.mapFromScene(sceneRect).boundingRect());
    title_->setText(QString::fromStdString(item->grid().name()));
    title_->show();
    title_->raise();
    title_->setFocus();
    title_->selectAll();
}

void CanvasInteractionController::commitInlineText(const QString& text)
{
    if (editTarget_ == EditTarget::Cell) {
        const core::Table* table = session_.model().tableById(editTableId_);
        if (table == nullptr || editRow_ < 0 || editCol_ < 0) {
            closeInline();
            return;
        }
        const core::CellKey key{editTableId_, table->rowIdAt(editRow_), table->colIdAt(editCol_)};
        const bool stored = commitCellInput(session_, key, text.toStdString());
        closeInline();
        if (!stored) {
            emit messageRaised(QStringLiteral("无法保存该内容"));
        }
        return;
    }
    if (editTarget_ == EditTarget::TextBox) {
        commitTextBoxText(text);
        return;
    }
    closeInline();
}

void CanvasInteractionController::commitTextBoxText(const QString& text)
{
    const core::CanvasObject* object = session_.model().objectById(editObjectId_);
    if (object != nullptr) {
        auto replacement = object->clone();
        if (auto* textBox = dynamic_cast<core::TextBox*>(replacement.get()); textBox != nullptr) {
            textBox->text = text.toStdString();
            session_.execute(std::make_unique<app::ReplaceObjectCommand>(std::move(replacement)));
        }
    }
    closeInline();
}

void CanvasInteractionController::repositionEditors()
{
    // The scene moved under a pointer that did not: which table it is on
    // changed all the same. Only while the pointer is on the canvas: a zoom
    // from the menu, with the pointer elsewhere, hovers nothing.
    if (!isDragging(state_) && pointerInside_) {
        updateHover(QPointF(view_.viewport()->mapFromGlobal(QCursor::pos())));
    }
    const double zoom = view_.transform().m11();
    if (inline_ != nullptr && inline_->isEditing() && editTarget_ == EditTarget::Cell) {
        if (const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(editTableId_) : nullptr) {
            inline_->setCellRect(cellViewportRect(item, editRow_, editCol_), zoom);
        }
    }
    if (formula_ != nullptr && formula_->isEditing()) {
        formula_->setZoom(zoom);
        formula_->moveAbove(formulaAnchor());
    }
    if (title_ != nullptr && title_->isVisible()) {
        if (const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(titleEditId_) : nullptr) {
            title_->setGeometry(view_.mapFromScene(item->mapRectToScene(item->titleRect())).boundingRect());
        }
    }
}

// ---- keyboard --------------------------------------------------------------------------------

void CanvasInteractionController::moveCurrent(int rowDelta, int colDelta, bool extend, bool wrap)
{
    TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(selection_.activeTable) : nullptr;
    if (item == nullptr) {
        return;
    }
    int rowCount = item->grid().rowCount();
    const int colCount = item->grid().colCount();
    if (rowCount <= 0 || colCount <= 0) {
        return;
    }
    int row = selection_.currentRow;
    int col = selection_.currentCol;
    if (wrap && colDelta != 0) {
        col += colDelta;
        if (col >= colCount) {
            col = 0;
            ++row;
        } else if (col < 0) {
            col = colCount - 1;
            --row;
        }
        if (row >= rowCount) {
            // Tab in the last cell adds a row first (PRD section 4.3).
            if (item->table() == nullptr) {
                return;
            }
            session_.execute(std::make_unique<app::InsertRowsCommand>(item->id(), rowCount, 1));
            rowCount = item->grid().rowCount();
        }
        row = std::clamp(row, 0, rowCount - 1);
    } else {
        row = std::clamp(row + rowDelta, 0, rowCount - 1);
        col = std::clamp(col + colDelta, 0, colCount - 1);
    }
    if (extend) {
        setCellSelection(selection_.anchorRow, selection_.anchorCol, row, col);
    } else {
        setCellSelection(row, col, row, col);
    }
    emitSelection();
    view_.showSceneRect(item->mapRectToScene(item->cellRect(row, col)));
}

bool CanvasInteractionController::onKeyDown(QKeyEvent* event)
{
    if (isEditing()) {
        // The editors have the focus and handle their own keys.
        return false;
    }
    const bool shift = event->modifiers() & Qt::ShiftModifier;
    const bool control = event->modifiers() & Qt::ControlModifier;

    // Objects selected (and no cell selection): nudge, delete, edit.
    if (!selection_.objects.empty() && !selection_.isCellSelection()) {
        const double step = shift ? 10.0 : 1.0;
        double dx = 0.0;
        double dy = 0.0;
        switch (event->key()) {
        case Qt::Key_Left: dx = -step; break;
        case Qt::Key_Right: dx = step; break;
        case Qt::Key_Up: dy = -step; break;
        case Qt::Key_Down: dy = step; break;
        case Qt::Key_Delete:
        case Qt::Key_Backspace: deleteSelection(); return true;
        case Qt::Key_Enter:
        case Qt::Key_Return:
            if (selection_.objects.size() == 1 && scene() != nullptr) {
                if (auto* item = scene()->objectItem(selection_.objects.front());
                    item != nullptr && item->object().type() == core::ObjectType::TextBox) {
                    startTextBoxEdit(item);
                }
            }
            return true;
        case Qt::Key_Escape:
            selection_.objects.clear();
            emitSelection();
            return true;
        default:
            return false;
        }
        std::vector<std::pair<core::EntityId, core::Rect>> bounds;
        for (const core::EntityId id : selection_.objects) {
            const core::CanvasObject* object = session_.model().objectById(id);
            if (object == nullptr || object->isLocked()) {
                continue;
            }
            core::Rect rect = object->bounds();
            rect.x += dx;
            rect.y += dy;
            bounds.emplace_back(id, rect);
        }
        if (!bounds.empty()) {
            session_.execute(std::make_unique<app::SetObjectBoundsCommand>(std::move(bounds)));
        }
        return true;
    }

    if (!selection_.hasTableFocus()) {
        return false;
    }
    const TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(selection_.activeTable) : nullptr;
    if (item == nullptr) {
        return false;
    }

    switch (event->key()) {
    case Qt::Key_Left: moveCurrent(0, -1, shift, false); return true;
    case Qt::Key_Right: moveCurrent(0, 1, shift, false); return true;
    case Qt::Key_Up: moveCurrent(-1, 0, shift, false); return true;
    case Qt::Key_Down: moveCurrent(1, 0, shift, false); return true;
    case Qt::Key_Tab: moveCurrent(0, 1, false, true); return true;
    case Qt::Key_Backtab: moveCurrent(0, -1, false, true); return true;
    case Qt::Key_Delete:
    case Qt::Key_Backspace: deleteSelection(); return true;
    case Qt::Key_Escape:
        if (selection_.isCellSelection()) {
            // Drop the selection to the current cell.
            setCellSelection(selection_.currentRow, selection_.currentCol, selection_.currentRow, selection_.currentCol);
            emitSelection();
        }
        return true;
    case Qt::Key_PageDown:
    case Qt::Key_PageUp: {
        const double rowHeight = std::max(item->rowHeight(std::max(selection_.currentRow, 0)), 1.0);
        const int visibleRows
            = std::max(1, static_cast<int>(view_.visibleSceneRect().height() / rowHeight) - 1);
        moveCurrent(event->key() == Qt::Key_PageDown ? visibleRows : -visibleRows, 0, shift, false);
        return true;
    }
    case Qt::Key_Home:
        if (control) {
            setCellSelection(0, 0, 0, 0);
            emitSelection();
            view_.showSceneRect(item->mapRectToScene(item->cellRect(0, 0)));
            return true;
        }
        return false;
    case Qt::Key_End:
        if (control) {
            const int lastRow = item->grid().rowCount() - 1;
            const int lastCol = item->grid().colCount() - 1;
            setCellSelection(lastRow, lastCol, lastRow, lastCol);
            emitSelection();
            view_.showSceneRect(item->mapRectToScene(item->cellRect(lastRow, lastCol)));
            return true;
        }
        return false;
    case Qt::Key_F2:
    case Qt::Key_Enter:
    case Qt::Key_Return: {
        // The data rows of a formula column open the formula of the column
        // (doc 01 section 5); anything else is edited in the cell.
        const int row = selection_.currentRow;
        const int col = selection_.currentCol;
        if (item->table() != nullptr && item->grid().isComputed(row, col)) {
            startFormulaEdit(row, col, QString());
        } else {
            startCellEdit(row, col, QString(), event->key() != Qt::Key_F2);
        }
        return true;
    }
    case Qt::Key_A:
        if (control) {
            selectAll();
            return true;
        }
        return false;
    default:
        break;
    }

    // A printable character starts an edit with that character.
    const QString typed = event->text();
    if (!typed.isEmpty() && typed.at(0).isPrint() && !control) {
        const int row = selection_.currentRow;
        const int col = selection_.currentCol;
        if (item->table() != nullptr && item->grid().isComputed(row, col)) {
            // Nothing can be typed into what a column formula computes: "="
            // goes on in the formula of the column, the rest is refused.
            if (typed == QStringLiteral("=")) {
                startFormulaEdit(row, col, QString());
            } else {
                emit messageRaised(QString::fromUtf8(kComputedCellMessage));
            }
            return true;
        }
        startCellEdit(row, col, typed, false);
        return true;
    }
    return false;
}

void CanvasInteractionController::onContextMenu(QContextMenuEvent* event)
{
    // The menu acts on the selection; what was right-clicked joins it when
    // it was not part of it.
    if (!isEditing()) {
        // The menu acts on what is under the pointer, tabs included: the
        // table there shows them first.
        pointerInside_ = true;
        updateHover(QPointF(event->pos()));
        const Pick pick = pickAt(QPointF(event->pos()));
        if (pick.table != nullptr) {
            TableGraphicsItem* item = pick.table;
            int row = pick.hit.row;
            int col = pick.hit.col;
            bool wholeRow = false;
            bool wholeColumn = false;
            bool inside = false;
            switch (pick.hit.zone) {
            case TableGraphicsItem::Zone::Cell:
                inside = selection_.isCellSelection() && selection_.activeTable == item->id()
                    && selection_.cells->normalized().contains(row, col);
                break;
            case TableGraphicsItem::Zone::RowAxis:
                wholeRow = row >= 0 && clampCell(item, row, col);
                break;
            case TableGraphicsItem::Zone::ColumnAxis:
            case TableGraphicsItem::Zone::FormulaBadge:
                wholeColumn = col >= 0 && clampCell(item, row, col);
                break;
            default:
                break;
            }
            if (!inside) {
                selection_.objects.clear();
                selection_.activeTable = item->id();
                if (wholeRow) {
                    setCellSelection(row, 0, row, item->grid().colCount() - 1); // the strip cell: the whole row
                } else if (wholeColumn) {
                    setCellSelection(0, col, item->grid().rowCount() - 1, col); // the strip cell: the whole column
                } else if (pick.hit.isCell()) {
                    setCellSelection(row, col, row, col);
                } else {
                    // The title, a handle or the card margin: the table as a whole.
                    selection_.cells.reset();
                    selection_.objects.push_back(item->id());
                }
                emitSelection();
            }
        } else if (pick.object != nullptr) {
            const core::EntityId id = pick.object->object().id();
            if (std::find(selection_.objects.begin(), selection_.objects.end(), id) == selection_.objects.end()) {
                selection_ = SelectionState{};
                selection_.objects.push_back(id);
                emitSelection();
            }
        }
    }
    emit contextMenuRequested();
}

// ---- mouse: press ----------------------------------------------------------------------------

void CanvasInteractionController::onPress(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        return;
    }
    if (title_ != nullptr && title_->isVisible()) {
        title_->cancelled_ = false;
        title_->hide();
        titleActive_ = false;
    }
    // A click elsewhere commits an inline edit and continues with the press.
    if (inline_ != nullptr && inline_->isEditing()) {
        finishEditing(true);
    }

    const QPointF viewportPos = event->position();
    // The tabs of the table under the pointer show before anything is picked
    // from them.
    pointerInside_ = true;
    updateHover(viewportPos);
    const Pick pick = pickAt(viewportPos);

    if (formula_ != nullptr && formula_->isEditing()) {
        // While the column formula editor is open, a press on any table's
        // cells picks a rectangle by its name; on a column strip, a column —
        // relative to the row being computed when it is a column of the
        // formula's own table; on a row strip of that table, the row the
        // preview computes (doc 01 section 6). A click elsewhere does not end
        // the edit.
        if (pick.table == nullptr) {
            return;
        }
        using Zone = TableGraphicsItem::Zone;
        state_ = State::PickingFormulaRef;
        drag_ = Drag{};
        drag_.pickItem = pick.table;
        drag_.tableId = pick.table->id();
        drag_.startScene = pick.scenePos;
        drag_.lastScene = pick.scenePos;
        if (pick.hit.zone == Zone::ColumnAxis || pick.hit.zone == Zone::FormulaBadge) {
            drag_.pickColumn = true;
            drag_.anchorCol = std::max(pick.hit.col, 0);
            drag_.pickCol = drag_.anchorCol;
        } else if (pick.hit.zone == Zone::RowAxis && pick.table->id() == editTableId_ && pick.hit.row >= 0) {
            drag_.isRowAxis = true;
            drag_.anchorRow = pick.hit.row;
        } else if (pick.hit.isCell()) {
            drag_.anchorRow = pick.hit.row;
            drag_.anchorCol = pick.hit.col;
            if (clampCell(pick.table, drag_.anchorRow, drag_.anchorCol)) {
                selection_.activeTable = pick.table->id();
                setCellSelection(drag_.anchorRow, drag_.anchorCol, drag_.anchorRow, drag_.anchorCol);
                emitSelection();
            }
        }
        return;
    }

    if (pick.object != nullptr) {
        handleObjectPress(pick, event->modifiers());
        return;
    }
    if (pick.table != nullptr && pick.hit.zone != TableGraphicsItem::Zone::None) {
        handleTablePress(pick, event->modifiers(), viewportPos);
        return;
    }

    // The empty canvas: a rubber band for objects.
    if (!(event->modifiers() & Qt::ShiftModifier)) {
        clearSelection();
    }
    state_ = State::RubberBandSelecting;
    drag_ = Drag{};
    drag_.startScene = pick.scenePos;
    drag_.lastScene = pick.scenePos;
    drag_.moved = false;
    if (CanvasScene* current = scene()) {
        current->setRubberBand(QRectF(pick.scenePos, pick.scenePos));
    }
}

void CanvasInteractionController::handleObjectPress(const Pick& pick, Qt::KeyboardModifiers modifiers)
{
    CanvasObjectItem* item = pick.object;
    const core::EntityId id = item->id();
    const bool locked = item->object().isLocked();
    const QPointF local = item->mapFromScene(pick.scenePos);
    const CanvasObjectItem::Handle handle = CanvasObjectItem::handleAt(item->objectRect(), local);
    const bool shift = modifiers & Qt::ShiftModifier;

    if (shift && contains(selection_.objects, id)) {
        // Shift-click on a selected object takes it back out.
        auto it = std::find(selection_.objects.begin(), selection_.objects.end(), id);
        selection_.objects.erase(it);
        if (state_ != State::Idle) {
            state_ = State::Idle;
        }
        emitSelection();
        return;
    }
    if (shift && !contains(selection_.objects, id)) {
        selection_.objects.push_back(id);
    } else if (!shift && !contains(selection_.objects, id)) {
        selection_.objects = {id};
        selection_.activeTable = core::kInvalidId;
        selection_.cells.reset();
    }

    drag_ = Drag{};
    drag_.startScene = pick.scenePos;
    drag_.lastScene = pick.scenePos;
    drag_.objectIds = selection_.objects;
    for (const core::EntityId selected : drag_.objectIds) {
        if (const core::CanvasObject* object = session_.model().objectById(selected)) {
            drag_.originalBounds.push_back(object->bounds());
        }
    }
    drag_.grabbedItem = item;
    drag_.handle = handle;
    drag_.originalRotation = item->object().rotation();
    drag_.itemStartPos = item->pos();
    drag_.moved = false;

    if (!locked && handle != CanvasObjectItem::Handle::None) {
        state_ = handle == CanvasObjectItem::Handle::Rotate ? State::RotatingObject : State::ResizingObject;
    } else if (!locked) {
        state_ = State::DraggingObjects;
    } else {
        state_ = State::Idle; // locked objects select but do not move
    }
    session_.breakMerge();
    emitSelection();
}

void CanvasInteractionController::handleControlPress(const Pick& pick, const QPointF& viewportPos)
{
    TableGraphicsItem* item = pick.table;
    core::Table* table = item->table();
    if (table == nullptr) {
        return;
    }
    int row = pick.hit.row;
    int col = pick.hit.col;
    if (!clampCell(item, row, col)) {
        return;
    }
    const core::CellKey key = cellKeyOf(item, row, col);
    if (table->isComputed(row, col)) {
        // The value is what the column's formula computes: no control changes it.
        emit messageRaised(QString::fromUtf8(kComputedCellMessage));
        return;
    }
    const core::CellFormat format = formatOf(key);
    const core::Cell* cell = table->cell(key.rowId, key.colId);
    const core::CellValue value = cell != nullptr ? cell->value : core::CellValue{};
    const double current = value.numeric().value_or(format.options.min);

    switch (pick.hit.control) {
    case TableGraphicsItem::Control::Checkbox: {
        // A checkbox toggles directly, without an editor (PRD section 5).
        const bool next = !(value.type() == core::CellValueType::Boolean && value.boolean());
        session_.execute(std::make_unique<app::EditCellsCommand>(
            std::vector{std::make_pair(key, core::CellValue::boolean(next))}));
        break;
    }
    case TableGraphicsItem::Control::Stars: {
        const QPointF local = item->mapFromScene(pick.scenePos);
        const QRectF stars = starsRectIn(item->cellRect(row, col));
        const double stepWidth = kStarSize + kStarGap;
        const int rating = std::clamp(static_cast<int>(std::floor((local.x() - stars.left()) / stepWidth)) + 1, 0, kStarCount);
        session_.execute(std::make_unique<app::EditCellsCommand>(
            std::vector{std::make_pair(key, core::CellValue::number(rating))}));
        break;
    }
    case TableGraphicsItem::Control::StepperUp:
    case TableGraphicsItem::Control::StepperDown: {
        const double step = format.options.step > 0.0 ? format.options.step : 1.0;
        const double next = pick.hit.control == TableGraphicsItem::Control::StepperUp
            ? std::min(current + step, format.options.max)
            : std::max(current - step, format.options.min);
        session_.execute(std::make_unique<app::EditCellsCommand>(
            std::vector{std::make_pair(key, core::CellValue::number(next))}));
        break;
    }
    case TableGraphicsItem::Control::Popup: {
        QMenu menu(view_.viewport());
        for (const std::string& option : format.options.popupOptions) {
            menu.addAction(QString::fromStdString(option));
        }
        if (!format.options.popupOptions.empty()) {
            if (QAction* chosen = menu.exec(view_.viewport()->mapToGlobal(viewportPos.toPoint()));
                chosen != nullptr) {
                session_.execute(std::make_unique<app::EditCellsCommand>(
                    std::vector{std::make_pair(key, core::CellValue::text(chosen->text().toStdString()))}));
            }
        }
        break;
    }
    case TableGraphicsItem::Control::Slider: {
        // The slider previews the knob and commits on release.
        state_ = State::SliderDragging;
        drag_ = Drag{};
        drag_.sliderTable = item->id();
        drag_.sliderRow = row;
        drag_.sliderCol = col;
        drag_.sliderOriginal = current;
        drag_.sliderValue = current;
        drag_.startScene = pick.scenePos;
        drag_.lastScene = pick.scenePos;
        break;
    }
    default:
        break;
    }
}

void CanvasInteractionController::handleTablePress(const Pick& pick, Qt::KeyboardModifiers modifiers,
    const QPointF& viewportPos)
{
    using Zone = TableGraphicsItem::Zone;
    TableGraphicsItem* item = pick.table;
    const core::EntityId id = item->id();
    const bool alreadyActive = selection_.activeTable == id;
    const bool shift = modifiers & Qt::ShiftModifier;

    switch (pick.hit.zone) {
    case Zone::MoveHandle:
    case Zone::Title:
    case Zone::Frame:
        state_ = State::MovingTable;
        drag_ = Drag{};
        drag_.tableId = id;
        drag_.item = item;
        drag_.itemStartPos = item->pos();
        drag_.startScene = pick.scenePos;
        drag_.lastScene = pick.scenePos;
        return;

    case Zone::ColumnDivider:
    case Zone::RowDivider: {
        if (item->table() == nullptr) {
            return; // query tables are laid out by the query
        }
        state_ = State::ResizingAxis;
        drag_ = Drag{};
        drag_.tableId = id;
        drag_.item = item;
        drag_.isRow = pick.hit.zone == Zone::RowDivider;
        drag_.axisIndex = drag_.isRow ? pick.hit.row : pick.hit.col;
        drag_.originalSize = drag_.isRow ? item->rowHeight(drag_.axisIndex) : item->columnWidth(drag_.axisIndex);
        drag_.finalSize = drag_.originalSize;
        drag_.startScene = pick.scenePos;
        drag_.lastScene = pick.scenePos;
        session_.breakMerge();
        return;
    }

    case Zone::FormulaBadge: {
        // The fx badge of a column opens the formula of that column (doc 01 section 4).
        if (pick.hit.col < 0 || pick.hit.col >= item->grid().colCount()) {
            return;
        }
        selection_.objects.clear();
        editColumnFormula(id, pick.hit.col);
        return;
    }

    case Zone::ColumnAxis: {
        // Dragging an already selected strip cell reorders the column.
        if (!shift && alreadyActive && selection_.cells.has_value() && selection_.cells->row1 <= 0
            && selection_.cells->row2 >= item->grid().rowCount() - 1 && selection_.cells->col1 <= pick.hit.col
            && pick.hit.col <= selection_.cells->col2) {
            state_ = State::ReorderingAxis;
            drag_ = Drag{};
            drag_.tableId = id;
            drag_.item = item;
            drag_.isRow = false;
            drag_.axisIndex = selection_.cells->col1;
            drag_.insertPos = -1;
            drag_.startScene = pick.scenePos;
            drag_.lastScene = pick.scenePos;
            return;
        }
        if (item->table() == nullptr) {
            return;
        }
        state_ = State::SelectingAxis;
        selection_.activeTable = id;
        selection_.objects.clear();
        session_.breakMerge();
        int col = pick.hit.col;
        if (!clampCell(item, drag_.anchorRow, col)) {
            return;
        }
        drag_.isRowAxis = false;
        if (shift && alreadyActive && selection_.cells.has_value()) {
            drag_.anchorRow = selection_.anchorRow;
            drag_.anchorCol = selection_.anchorCol;
            setCellSelection(drag_.anchorRow, drag_.anchorCol, item->grid().rowCount() - 1, col);
        } else {
            setCellSelection(0, col, item->grid().rowCount() - 1, col);
            drag_.anchorRow = 0;
            drag_.anchorCol = col;
        }
        emitSelection();
        return;
    }

    case Zone::RowAxis: {
        if (!shift && alreadyActive && selection_.cells.has_value() && selection_.cells->col1 <= 0
            && selection_.cells->col2 >= item->grid().colCount() - 1 && selection_.cells->row1 <= pick.hit.row
            && pick.hit.row <= selection_.cells->row2) {
            state_ = State::ReorderingAxis;
            drag_ = Drag{};
            drag_.tableId = id;
            drag_.item = item;
            drag_.isRow = true;
            drag_.axisIndex = selection_.cells->row1;
            drag_.insertPos = -1;
            drag_.startScene = pick.scenePos;
            drag_.lastScene = pick.scenePos;
            return;
        }
        state_ = State::SelectingAxis;
        selection_.activeTable = id;
        selection_.objects.clear();
        session_.breakMerge();
        int row = pick.hit.row;
        int col = 0;
        if (!clampCell(item, row, col)) {
            return;
        }
        drag_.isRowAxis = true;
        if (shift && alreadyActive && selection_.cells.has_value()) {
            drag_.anchorRow = selection_.anchorRow;
            drag_.anchorCol = selection_.anchorCol;
            setCellSelection(drag_.anchorRow, drag_.anchorCol, row, item->grid().colCount() - 1);
        } else {
            setCellSelection(row, 0, row, item->grid().colCount() - 1);
            drag_.anchorRow = row;
            drag_.anchorCol = 0;
        }
        emitSelection();
        return;
    }

    case Zone::AddColumnHandle:
    case Zone::AddRowHandle:
    case Zone::AddCornerHandle: {
        if (item->table() == nullptr) {
            return;
        }
        state_ = State::HandleDragging;
        drag_ = Drag{};
        drag_.tableId = id;
        drag_.item = item;
        drag_.addCols = pick.hit.zone != Zone::AddRowHandle;
        drag_.addRows = pick.hit.zone != Zone::AddColumnHandle;
        drag_.addCount = 0;
        drag_.startScene = pick.scenePos;
        drag_.lastScene = pick.scenePos;
        return;
    }

    case Zone::Cell: {
        // The autofill handle sits on the bottom-right corner of the
        // selection of the active table.
        if (alreadyActive && selection_.isCellSelection()
            && (pick.scenePos - item->mapToScene(item->rangeRect(selection_.cells->normalized()).bottomRight()))
                    .manhattanLength()
                <= kAutofillHandleRadius) {
            state_ = State::AutofillDragging;
            drag_ = Drag{};
            drag_.tableId = id;
            drag_.item = item;
            drag_.seed = selection_.cells->normalized();
            drag_.filled = drag_.seed;
            drag_.startScene = pick.scenePos;
            drag_.lastScene = pick.scenePos;
            return;
        }
        if (pick.hit.control != TableGraphicsItem::Control::None) {
            selection_.activeTable = id;
            setCellSelection(pick.hit.row, pick.hit.col, pick.hit.row, pick.hit.col);
            emitSelection();
            handleControlPress(pick, viewportPos);
            return;
        }
        state_ = State::SelectingCells;
        selection_.activeTable = id;
        selection_.objects.clear();
        session_.breakMerge();
        int row = std::max(pick.hit.row, 0);
        int col = std::max(pick.hit.col, 0);
        if (!clampCell(item, row, col)) {
            return;
        }
        if (shift && alreadyActive && selection_.cells.has_value()) {
            drag_.anchorRow = selection_.anchorRow;
            drag_.anchorCol = selection_.anchorCol;
            setCellSelection(drag_.anchorRow, drag_.anchorCol, row, col);
        } else {
            setCellSelection(row, col, row, col);
            drag_.anchorRow = row;
            drag_.anchorCol = col;
        }
        emitSelection();
        return;
    }

    default:
        return;
    }
}

// ---- mouse: move -----------------------------------------------------------------------------

void CanvasInteractionController::onMove(QMouseEvent* event)
{
    if (!isDragging(state_)) {
        pointerInside_ = true;
        updateHover(event->position());
    }
    const QPointF scenePos = view_.mapToScene(event->position().toPoint());
    switch (state_) {
    case State::SelectingCells: {
        TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(selection_.activeTable) : nullptr;
        if (item == nullptr) {
            return;
        }
        const QPointF local = item->mapFromScene(scenePos);
        int row = item->rowAt(local.y());
        int col = item->columnAt(local.x());
        if (!clampCell(item, row, col)) {
            return;
        }
        setCellSelection(drag_.anchorRow, drag_.anchorCol, row, col);
        drag_.moved = true;
        emitSelection();
        break;
    }
    case State::SelectingAxis: {
        TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(selection_.activeTable) : nullptr;
        if (item == nullptr || !selection_.cells.has_value()) {
            return;
        }
        const QPointF local = item->mapFromScene(scenePos);
        if (drag_.isRowAxis) {
            int row = item->rowAt(local.y());
        int col = 0;
            if (!clampCell(item, row, col)) {
                return;
            }
            setCellSelection(drag_.anchorRow, drag_.anchorCol, row, item->grid().colCount() - 1);
        } else {
            int row = 0;
            int col = item->columnAt(local.x());
            if (!clampCell(item, row, col)) {
                return;
            }
            setCellSelection(drag_.anchorRow, drag_.anchorCol, item->grid().rowCount() - 1, col);
        }
        emitSelection();
        break;
    }
    case State::RubberBandSelecting: {
        CanvasScene* current = scene();
        if (current == nullptr) {
            return;
        }
        const QRectF band = QRectF(drag_.startScene, scenePos).normalized();
        current->setRubberBand(band);
        drag_.moved = true;
        selection_.objects.clear();
        for (QGraphicsItem* item : current->documentItems()) {
            if (item->sceneBoundingRect().intersects(band)) {
                if (auto* table = dynamic_cast<TableGraphicsItem*>(item); table != nullptr) {
                    selection_.objects.push_back(table->id());
                } else if (auto* object = dynamic_cast<CanvasObjectItem*>(item); object != nullptr) {
                    selection_.objects.push_back(object->id());
                }
            }
        }
        emitSelection();
        break;
    }
    case State::DraggingObjects: {
        CanvasScene* current = scene();
        if (current == nullptr) {
            return;
        }
        QPointF delta = scenePos - drag_.startScene;
        if (!drag_.moved && delta.manhattanLength() <= 2.0) {
            return;
        }
        drag_.moved = true;
        if (event->modifiers() & Qt::ShiftModifier) {
            // Restrict the move to the dominant axis (PRD section 3.1).
            if (std::abs(delta.x()) >= std::abs(delta.y())) {
                delta.setY(0.0);
            } else {
                delta.setX(0.0);
            }
        }
        // Smart guides snap the grabbed object to its neighbours (PRD 3.1).
        QPointF snapped = delta;
        std::vector<double> guideX;
        std::vector<double> guideY;
        std::vector<core::Rect> others;
        for (QGraphicsItem* item : current->documentItems()) {
            // Skip the objects being dragged.
            if (std::any_of(drag_.objectIds.begin(), drag_.objectIds.end(), [item, current](core::EntityId id) {
                    return current->itemFor(id) == item;
                })) {
                continue;
            }
            const QRectF bounds = item->sceneBoundingRect();
            others.push_back(core::Rect{bounds.x(), bounds.y(), bounds.width(), bounds.height()});
        }
        if (drag_.grabbedItem != nullptr) {
            const QRectF original(drag_.itemStartPos, drag_.grabbedItem->objectRect().size());
            const QRectF proposed = original.translated(delta);
            const core::SnapResult snap = core::SmartGuideSolver::solve(
                core::Rect{proposed.x(), proposed.y(), proposed.width(), proposed.height()}, others, kSnapTolerance);
            snapped = QPointF(delta.x() + snap.dx, delta.y() + snap.dy);
            guideX = snap.verticalGuides;
            guideY = snap.horizontalGuides;
        }
        for (std::size_t i = 0; i < drag_.objectIds.size() && i < drag_.originalBounds.size(); ++i) {
            if (auto* objectItem = dynamic_cast<CanvasObjectItem*>(current->itemFor(drag_.objectIds[i]));
                objectItem != nullptr) {
                objectItem->setPos(drag_.originalBounds[i].x + snapped.x(), drag_.originalBounds[i].y + snapped.y());
            }
        }
        current->setSmartGuides(smartGuideLines(guideX, guideY));
        break;
    }
    case State::ResizingObject: {
        if (drag_.grabbedItem == nullptr || drag_.originalBounds.empty()) {
            return;
        }
        drag_.moved = true;
        const QRectF original(drag_.itemStartPos.x(), drag_.itemStartPos.y(), drag_.originalBounds.front().width,
            drag_.originalBounds.front().height);
        const QRectF resized = CanvasObjectItem::dragged(original, drag_.handle, drag_.startScene, scenePos);
        drag_.resizedBounds = core::Rect{resized.left(), resized.top(), resized.width(), resized.height()};
        // Silent preview: the model bounds change without events; the command
        // runs on release (doc 02 section 4).
        drag_.grabbedItem->object().setBounds(drag_.resizedBounds);
        drag_.grabbedItem->syncFromModel();
        break;
    }
    case State::RotatingObject: {
        if (drag_.grabbedItem == nullptr || drag_.originalBounds.empty()) {
            return;
        }
        drag_.moved = true;
        const QRectF original(drag_.itemStartPos.x(), drag_.itemStartPos.y(), drag_.originalBounds.front().width,
            drag_.originalBounds.front().height);
        const QPointF centre = original.center();
        const double angleStart = std::atan2(drag_.startScene.y() - centre.y(), drag_.startScene.x() - centre.x());
        const double angleNow = std::atan2(scenePos.y() - centre.y(), scenePos.x() - centre.x());
        double degrees = drag_.originalRotation + (angleNow - angleStart) * 180.0 / 3.14159265358979323846;
        if (event->modifiers() & Qt::ShiftModifier) {
            degrees = std::round(degrees / 15.0) * 15.0;
        }
        drag_.finalRotation = std::fmod(degrees, 360.0);
        drag_.grabbedItem->setRotation(drag_.finalRotation);
        break;
    }
    case State::ResizingAxis: {
        if (drag_.item == nullptr || drag_.item->table() == nullptr) {
            return;
        }
        const QPointF startLocal = drag_.item->mapFromScene(drag_.startScene);
        const QPointF local = drag_.item->mapFromScene(scenePos);
        const double along = drag_.isRow ? local.y() - startLocal.y() : local.x() - startLocal.x();
        const double size = std::max(kMinAxisSize, drag_.originalSize + along);
        if (std::abs(size - drag_.finalSize) < 0.5) {
            return;
        }
        drag_.finalSize = size;
        drag_.moved = true;
        // The preview writes the size into the model without events; the
        // command runs on release (doc 02 section 4).
        core::Table* table = drag_.item->table();
        if (drag_.isRow) {
            table->rows.at(static_cast<std::size_t>(drag_.axisIndex)).height = size;
        } else {
            table->cols.at(static_cast<std::size_t>(drag_.axisIndex)).width = size;
        }
        drag_.item->syncGeometry();
        break;
    }
    case State::ReorderingAxis: {
        if (drag_.item == nullptr) {
            return;
        }
        const QPointF local = drag_.item->mapFromScene(scenePos);
        const int total = drag_.isRow ? drag_.item->grid().rowCount() : drag_.item->grid().colCount();
        int pos = drag_.isRow ? drag_.item->rowAt(local.y()) : drag_.item->columnAt(local.x());
        pos = std::clamp(pos, 0, total - 1);
        if (pos == drag_.insertPos) {
            break;
        }
        drag_.insertPos = pos;
        drag_.moved = true;
        if (CanvasScene* current = scene()) {
            // The insertion line sits before the target position.
            if (drag_.isRow) {
                const double y = drag_.item->mapToScene(QPointF(0, drag_.item->rowTop(pos))).y();
                const double left = drag_.item->mapToScene(QPointF(-drag_.item->chrome().axisWidth, 0)).x();
                const double right = drag_.item->mapToScene(QPointF(drag_.item->contentWidth(), 0)).x();
                current->setInsertionLine(QLineF(left, y, right, y));
            } else {
                const double x = drag_.item->mapToScene(QPointF(drag_.item->columnLeft(pos), 0)).x();
                const double top = drag_.item->mapToScene(QPointF(0, -drag_.item->chrome().axisHeight)).y();
                const double bottom = drag_.item->mapToScene(QPointF(0, drag_.item->contentHeight())).y();
                current->setInsertionLine(QLineF(x, top, x, bottom));
            }
        }
        break;
    }
    case State::AutofillDragging: {
        TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(drag_.tableId) : nullptr;
        if (item == nullptr) {
            return;
        }
        const QPointF local = item->mapFromScene(scenePos);
        int row = item->rowAt(local.y());
        int col = item->columnAt(local.x());
        if (!clampCell(item, row, col)) {
            return;
        }
        const CellRange seed = drag_.seed;
        // Extend along the dominant axis from the edge the drag grew out of.
        const bool verticalCandidate = row > seed.row2 || row < seed.row1;
        const bool horizontalCandidate = col > seed.col2 || col < seed.col1;
        if (verticalCandidate && (!horizontalCandidate || std::abs(row - seed.row2) >= std::abs(col - seed.col2))) {
            drag_.filled = CellRange{std::min(seed.row1, row), seed.col1, std::max(seed.row2, row), seed.col2};
        } else if (horizontalCandidate) {
            drag_.filled = CellRange{seed.row1, std::min(seed.col1, col), seed.row2, std::max(seed.col2, col)};
        } else {
            drag_.filled = seed;
        }
        drag_.moved = !(drag_.filled == drag_.seed);
        selection_.cells = drag_.filled;
        emitSelection();
        break;
    }
    case State::HandleDragging: {
        if (drag_.item == nullptr) {
            return;
        }
        const QPointF delta = scenePos - drag_.startScene;
        const double defaultWidth = drag_.item->table() != nullptr ? drag_.item->table()->options.defaultColWidth : 108.0;
        const double defaultHeight
            = drag_.item->table() != nullptr ? drag_.item->table()->options.defaultRowHeight : 26.0;
        int count = 1;
        if (drag_.addCols && drag_.addRows) {
            const int cols = delta.x() > 3.0 ? std::max(1, static_cast<int>(std::lround(delta.x() / defaultWidth))) : 1;
            const int rows = delta.y() > 3.0 ? std::max(1, static_cast<int>(std::lround(delta.y() / defaultHeight))) : 1;
            count = std::max(cols, rows);
        } else if (drag_.addCols && std::abs(delta.x()) > 3.0) {
            count = std::max(1, static_cast<int>(std::lround(delta.x() / defaultWidth)));
        } else if (drag_.addRows && std::abs(delta.y()) > 3.0) {
            count = std::max(1, static_cast<int>(std::lround(delta.y() / defaultHeight)));
        }
        drag_.addCount = count;
        drag_.moved = delta.manhattanLength() > 6.0;
        if (CanvasScene* current = scene()) {
            current->setCountBadge(QString::number(count), scenePos + QPointF(14.0, -14.0));
        }
        break;
    }
    case State::MovingTable: {
        if (drag_.item == nullptr) {
            return;
        }
        const QPointF delta = scenePos - drag_.startScene;
        if (!drag_.moved && delta.manhattanLength() <= 2.0) {
            return;
        }
        drag_.moved = true;
        // Preview: the item moves; the model follows only on release.
        drag_.item->setPos(drag_.itemStartPos + delta);
        break;
    }
    case State::PickingFormulaRef: {
        TableGraphicsItem* item = drag_.pickItem;
        if (item == nullptr || formula_ == nullptr || !formula_->isEditing()) {
            return;
        }
        const QPointF local = item->mapFromScene(scenePos);
        if (drag_.isRowAxis) {
            // Along the row strips of the formula's table the preview follows.
            int row = item->rowAt(local.y());
            int col = 0;
            if (clampCell(item, row, col) && item->grid().isBodyRow(row)) {
                drag_.anchorRow = row;
                if (formula_->where().rowPos != row) {
                    formula_->setPreviewRow(row);
                }
            }
            break;
        }
        if (drag_.pickColumn) {
            // Several columns make a range of them.
            int row = 0;
            int col = item->columnAt(local.x());
            if (clampCell(item, row, col)) {
                drag_.pickCol = col;
            }
            break;
        }
        int row = item->rowAt(local.y());
        int col = item->columnAt(local.x());
        if (!clampCell(item, row, col)) {
            return;
        }
        setCellSelection(drag_.anchorRow, drag_.anchorCol, row, col);
        emitSelection();
        break;
    }
    case State::SliderDragging: {
        TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(drag_.sliderTable) : nullptr;
        core::Table* table = item != nullptr ? item->table() : nullptr;
        if (item == nullptr || table == nullptr) {
            return;
        }
        const QPointF local = item->mapFromScene(scenePos);
        const QRectF rect = item->cellRect(drag_.sliderRow, drag_.sliderCol);
        const QRectF track = sliderTrackRectIn(rect);
        const double fraction = std::clamp((local.x() - track.left()) / std::max(track.width(), 1.0), 0.0, 1.0);
        const core::CellFormat format = formatOf(cellKeyOf(item, drag_.sliderRow, drag_.sliderCol));
        const double minimum = std::min(format.options.min, format.options.max);
        const double maximum = std::max(format.options.min, format.options.max);
        const double step = format.options.step > 0.0 ? format.options.step : 1.0;
        double value = format.options.min + fraction * (format.options.max - format.options.min);
        value = format.options.min + std::round((value - format.options.min) / step) * step;
        value = std::clamp(value, minimum, maximum);
        drag_.sliderValue = value;
        drag_.moved = true;
        // Preview the knob directly in the model, without events.
        const core::EntityId rowId = item->grid().rowIdAt(drag_.sliderRow);
        const core::EntityId colId = item->grid().colIdAt(drag_.sliderCol);
        core::Cell& previewCell = table->cellOrCreate(rowId, colId);
        previewCell.value = core::CellValue::number(value);
        item->update();
        break;
    }
    default:
        break;
    }
    drag_.lastScene = scenePos;
}

// ---- mouse: release --------------------------------------------------------------------------

void CanvasInteractionController::onRelease(QMouseEvent* event)
{
    const QPointF scenePos = view_.mapToScene(event->position().toPoint());
    switch (state_) {
    case State::SelectingCells:
    case State::SelectingAxis:
        state_ = State::Idle;
        break;

    case State::RubberBandSelecting:
        if (CanvasScene* current = scene()) {
            current->setRubberBand(std::nullopt);
        }
        state_ = State::Idle;
        emitSelection();
        break;

    case State::DraggingObjects:
        finishObjectDrag(drag_.moved);
        state_ = State::Idle;
        break;

    case State::ResizingObject: {
        if (drag_.grabbedItem != nullptr && drag_.moved) {
            const core::EntityId id = drag_.grabbedItem->id();
            // Roll the preview back, then let the command persist the final
            // bounds (doc 02 section 4).
            if (!drag_.originalBounds.empty()) {
                drag_.grabbedItem->object().setBounds(drag_.originalBounds.front());
            }
            drag_.grabbedItem->syncFromModel();
            session_.execute(std::make_unique<app::SetObjectBoundsCommand>(
                std::vector{std::make_pair(id, drag_.resizedBounds)}));
        }
        state_ = State::Idle;
        break;
    }

    case State::RotatingObject: {
        if (drag_.grabbedItem != nullptr && drag_.moved) {
            const core::EntityId id = drag_.grabbedItem->id();
            drag_.grabbedItem->setRotation(drag_.originalRotation);
            session_.execute(std::make_unique<app::RotateObjectCommand>(id, drag_.finalRotation));
        }
        state_ = State::Idle;
        break;
    }

    case State::ResizingAxis: {
        if (drag_.item != nullptr && drag_.moved && drag_.item->table() != nullptr) {
            core::Table* table = drag_.item->table();
            // Roll the preview back, then run the command.
            if (drag_.isRow) {
                table->rows.at(static_cast<std::size_t>(drag_.axisIndex)).height = drag_.originalSize;
            } else {
                table->cols.at(static_cast<std::size_t>(drag_.axisIndex)).width = drag_.originalSize;
            }
            drag_.item->syncGeometry();
            const std::vector<std::pair<int, double>> sizes{{drag_.axisIndex, drag_.finalSize}};
            if (drag_.isRow) {
                session_.execute(std::make_unique<app::ResizeRowsCommand>(drag_.tableId, sizes));
            } else {
                session_.execute(std::make_unique<app::ResizeColumnsCommand>(drag_.tableId, sizes));
            }
        }
        state_ = State::Idle;
        break;
    }

    case State::ReorderingAxis: {
        if (CanvasScene* current = scene()) {
            current->setInsertionLine(std::nullopt);
        }
        if (drag_.item != nullptr && drag_.moved && drag_.insertPos >= 0) {
            const int count = drag_.isRow ? (selection_.cells.has_value() ? selection_.cells->rowCount() : 1)
                                          : (selection_.cells.has_value() ? selection_.cells->colCount() : 1);
            const int fromPos = drag_.axisIndex;
            const int total = drag_.isRow ? drag_.item->grid().rowCount() : drag_.item->grid().colCount();
            int toPos = drag_.insertPos;
            if (toPos > fromPos) {
                toPos = std::max(fromPos, toPos - count + 1);
            }
            toPos = std::clamp(toPos, 0, std::max(0, total - 1));
            if (toPos != fromPos) {
                if (drag_.isRow) {
                    session_.execute(std::make_unique<app::MoveRowsCommand>(drag_.tableId, fromPos, count, toPos));
                } else {
                    session_.execute(std::make_unique<app::MoveColumnsCommand>(drag_.tableId, fromPos, count, toPos));
                }
                // Keep the selection on the moved strip.
                if (selection_.cells.has_value()) {
                    const int shift = toPos - fromPos;
                    if (drag_.isRow) {
                        selection_.cells->row1 += shift;
                        selection_.cells->row2 += shift;
                    } else {
                        selection_.cells->col1 += shift;
                        selection_.cells->col2 += shift;
                    }
                    emitSelection();
                }
            }
        }
        state_ = State::Idle;
        break;
    }

    case State::AutofillDragging: {
        const CellRange seed = drag_.seed;
        const CellRange filled = drag_.filled;
        performAutofill(seed, filled);
        if (!(filled == seed)) {
            selection_.cells = filled;
            selection_.anchorRow = seed.row1;
            selection_.anchorCol = seed.col1;
            selection_.currentRow = filled.row2;
            selection_.currentCol = filled.col2;
        }
        state_ = State::Idle;
        emitSelection();
        break;
    }

    case State::HandleDragging: {
        if (CanvasScene* current = scene()) {
            current->setCountBadge(QString(), std::nullopt);
        }
        if (drag_.item != nullptr && drag_.item->table() != nullptr) {
            const int count = drag_.moved ? std::max(1, drag_.addCount) : 1;
            core::Table* table = drag_.item->table();
            if (drag_.addCols) {
                session_.execute(std::make_unique<app::InsertColumnsCommand>(
                    drag_.tableId, static_cast<int>(table->cols.size()), count));
            }
            if (drag_.addRows) {
                session_.execute(std::make_unique<app::InsertRowsCommand>(
                    drag_.tableId, static_cast<int>(table->rows.size()), count));
            }
        }
        state_ = State::Idle;
        break;
    }

    case State::MovingTable: {
        if (drag_.item != nullptr) {
            if (drag_.moved) {
                const core::CanvasObject* object = session_.model().objectById(drag_.tableId);
                if (object != nullptr) {
                    // Roll the preview back, then move through the command.
                    drag_.item->setPos(object->x(), object->y());
                    const QPointF delta = scenePos - drag_.startScene;
                    core::Rect rect = object->bounds();
                    rect.x += delta.x();
                    rect.y += delta.y();
                    session_.execute(std::make_unique<app::SetObjectBoundsCommand>(
                        std::vector{std::make_pair(drag_.tableId, rect)}));
                }
            } else {
                // A click on the handle selects the table as a whole.
                selection_.activeTable = drag_.tableId;
                selection_.cells.reset();
                selection_.objects = {drag_.tableId};
                emitSelection();
            }
        }
        state_ = State::Idle;
        break;
    }

    case State::PickingFormulaRef: {
        TableGraphicsItem* item = drag_.pickItem;
        if (item != nullptr && formula_ != nullptr && formula_->isEditing()) {
            const formula::Location where = formula_->where();
            if (drag_.isRowAxis) {
                // A row strip of the formula's table chose the row the preview
                // computes; the panel now opens under that cell.
                editRow_ = formula_->where().rowPos;
                setCellSelection(editRow_, where.colPos, editRow_, where.colPos);
                formula_->moveAbove(formulaAnchor());
            } else if (drag_.pickColumn) {
                // A column of the formula's own table is relative to the row
                // being computed; any other column is named by its table.
                const int col1 = std::min(drag_.anchorCol, drag_.pickCol);
                const int col2 = std::max(drag_.anchorCol, drag_.pickCol);
                std::string text;
                if (item->id() == where.tableId && col1 == col2) {
                    text = formula::FormulaCompiler::columnReferenceText(session_.model(), where, col1);
                } else {
                    formula::FormulaCompiler::CellRect rect{0, col1, 0, col2};
                    rect.wholeColumns = true;
                    text = formula::FormulaCompiler::referenceText(session_.model(), where, item->id(), rect);
                }
                if (!text.empty()) {
                    formula_->insertReference(QString::fromStdString(text));
                }
            } else {
                int row1 = drag_.anchorRow;
                int col1 = drag_.anchorCol;
                const QPointF local = item->mapFromScene(scenePos);
                int row2 = item->rowAt(local.y());
                int col2 = item->columnAt(local.x());
                if (clampCell(item, row2, col2)) {
                    const formula::FormulaCompiler::CellRect rect{std::min(row1, row2), std::min(col1, col2),
                        std::max(row1, row2), std::max(col1, col2)};
                    const std::string text = formula::FormulaCompiler::referenceText(session_.model(), where, item->id(), rect);
                    if (!text.empty()) {
                        formula_->insertReference(QString::fromStdString(text));
                    }
                }
            }
            // The selection returns to the cell whose value the preview computes.
            selection_.activeTable = where.tableId;
            if (where.rowPos >= 0 && where.colPos >= 0) {
                setCellSelection(where.rowPos, where.colPos, where.rowPos, where.colPos);
            }
        }
        state_ = State::EditingFormula;
        emitSelection();
        break;
    }

    case State::SliderDragging: {
        TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(drag_.sliderTable) : nullptr;
        core::Table* table = item != nullptr ? item->table() : nullptr;
        if (item != nullptr && table != nullptr) {
            const core::EntityId rowId = item->grid().rowIdAt(drag_.sliderRow);
            const core::EntityId colId = item->grid().colIdAt(drag_.sliderCol);
            // Roll the preview back, then store the final value.
            core::Cell& previewCell = table->cellOrCreate(rowId, colId);
            previewCell.value = core::CellValue::number(drag_.sliderOriginal);
            if (previewCell.isBlank()) {
                table->pruneCell(rowId, colId);
            }
            item->update();
            if (drag_.moved && drag_.sliderValue != drag_.sliderOriginal) {
                session_.execute(std::make_unique<app::EditCellsCommand>(
                    std::vector{std::make_pair(core::CellKey{drag_.sliderTable, rowId, colId},
                        core::CellValue::number(drag_.sliderValue))}));
            }
        }
        state_ = State::Idle;
        break;
    }

    default:
        // An editor opened on the press (the fx badge of a column) keeps the
        // state it set.
        if (state_ != State::EditingFormula && state_ != State::EditingText) {
            state_ = State::Idle;
        }
        break;
    }
    // The drag is over: the table under the pointer is the hovered one again.
    if (!isDragging(state_)) {
        pointerInside_ = true;
        updateHover(event->position());
    }
}

// ---- mouse: double click ---------------------------------------------------------------------

void CanvasInteractionController::onDoubleClick(QMouseEvent* event)
{
    if (formula_ != nullptr && formula_->isEditing()) {
        return;
    }
    if (inline_ != nullptr && inline_->isEditing()) {
        finishEditing(true);
    }
    const Pick pick = pickAt(event->position());
    if (pick.object != nullptr) {
        if (pick.object->object().type() == core::ObjectType::TextBox) {
            startTextBoxEdit(pick.object);
        }
        return;
    }
    if (pick.table == nullptr) {
        return;
    }
    selection_.activeTable = pick.table->id();
    emitSelection();
    switch (pick.hit.zone) {
    case TableGraphicsItem::Zone::FormulaBadge:
        // The same click as a single one on the badge.
        if (pick.hit.col >= 0) {
            startFormulaEdit(-1, pick.hit.col, QString());
        }
        return;
    case TableGraphicsItem::Zone::Cell: {
        if (pick.hit.row < 0 || pick.hit.col < 0) {
            return;
        }
        if (pick.table->table() != nullptr && pick.table->grid().isComputed(pick.hit.row, pick.hit.col)) {
            // Double-clicking what a column formula computes opens the
            // formula of the column (doc 01 section 5).
            startFormulaEdit(pick.hit.row, pick.hit.col, QString());
        } else {
            setCellSelection(pick.hit.row, pick.hit.col, pick.hit.row, pick.hit.col);
            startCellEdit(pick.hit.row, pick.hit.col, QString(), true);
        }
        return;
    }
    case TableGraphicsItem::Zone::Title:
        startTitleEdit(pick.table);
        return;
    case TableGraphicsItem::Zone::ColumnDivider: {
        // Double-click a divider fits the widest content of the column.
        if (pick.table->table() == nullptr) {
            return;
        }
        const int col = pick.hit.col;
        double width = 30.0;
        const QFontMetrics metrics(theme().sans(theme().cellFontSize));
        for (int row = 0; row < pick.table->grid().rowCount(); ++row) {
            const QString text = TableGraphicsItem::displayText(session_.model(), pick.table->grid(), row, col);
            if (!text.isEmpty()) {
                width = std::max(width, static_cast<double>(metrics.horizontalAdvance(text)) + 14.0);
            }
        }
        session_.execute(
            std::make_unique<app::ResizeColumnsCommand>(pick.table->id(), std::vector{std::make_pair(col, width)}));
        return;
    }
    default:
        return;
    }
}

// ---- drags: helpers --------------------------------------------------------------------------

void CanvasInteractionController::finishObjectDrag(bool commit)
{
    if (CanvasScene* current = scene()) {
        current->setSmartGuides({});
    }
    if (!commit) {
        return;
    }
    const QPointF delta = drag_.lastScene - drag_.startScene;
    std::vector<std::pair<core::EntityId, core::Rect>> bounds;
    for (std::size_t i = 0; i < drag_.objectIds.size() && i < drag_.originalBounds.size(); ++i) {
        const core::CanvasObject* object = session_.model().objectById(drag_.objectIds[i]);
        if (object == nullptr || object->isLocked()) {
            continue;
        }
        QGraphicsItem* item = scene() != nullptr ? scene()->itemFor(drag_.objectIds[i]) : nullptr;
        if (auto* objectItem = dynamic_cast<CanvasObjectItem*>(item); objectItem != nullptr) {
            // Roll the preview back: the item returns to the model position.
            objectItem->setPos(object->x(), object->y());
        }
        core::Rect rect = drag_.originalBounds[i];
        rect.x += delta.x();
        rect.y += delta.y();
        bounds.emplace_back(drag_.objectIds[i], rect);
    }
    if (!bounds.empty()) {
        session_.execute(std::make_unique<app::SetObjectBoundsCommand>(std::move(bounds)));
    }
}

std::vector<QLineF> CanvasInteractionController::smartGuideLines(const std::vector<double>& vertical,
    const std::vector<double>& horizontal) const
{
    std::vector<QLineF> lines;
    const QRectF visible = view_.visibleSceneRect();
    for (const double x : vertical) {
        lines.emplace_back(x, visible.top(), x, visible.bottom());
    }
    for (const double y : horizontal) {
        lines.emplace_back(visible.left(), y, visible.right(), y);
    }
    return lines;
}

void CanvasInteractionController::performAutofill(const CellRange& seedRange, const CellRange& filledRange)
{
    TableGraphicsItem* item = scene() != nullptr ? scene()->tableItem(drag_.tableId) : nullptr;
    core::Table* table = item != nullptr ? item->table() : nullptr;
    if (table == nullptr) {
        return;
    }
    const CellRange seed = seedRange.normalized();
    const CellRange filled = filledRange.normalized();
    if (seed == filled || !seed.isValid() || !filled.isValid()) {
        return;
    }
    const int rowCount = item->grid().rowCount();
    const int colCount = item->grid().colCount();
    if (seed.row2 >= rowCount || seed.col2 >= colCount) {
        return;
    }

    const bool vertical = filled.row2 > seed.row2 || filled.row1 < seed.row1;
    const bool horizontal = !vertical && (filled.col2 > seed.col2 || filled.col1 < seed.col1);
    if (!vertical && !horizontal) {
        return;
    }

    // Autofill copies values and continues series. A formula is a property of
    // the column and needs no filling (doc 01 section 5): the data rows of a
    // formula column are left to the column's formula.
    std::vector<std::pair<core::CellKey, core::CellValue>> literals;
    std::unordered_map<std::string, std::vector<core::CellKey>> styleGroups;

    // One "line" of the fill runs along the fill direction; the seeds along
    // it drive the series (core::Autofill).
    const auto fillVerticalLine = [&](int col) {
        const bool down = filled.row2 > seed.row2;
        std::vector<core::CellValue> seedValues;
        for (int row = down ? seed.row1 : seed.row2; down ? row <= seed.row2 : row >= seed.row1; row += down ? 1 : -1) {
            const core::CellValue& value = table->valueAt(row, col);
            if (!value.isEmpty()) {
                seedValues.push_back(value);
            }
        }
        const int seedCount = seed.rowCount();
        const int start = down ? seed.row2 + 1 : filled.row1;
        const int end = down ? filled.row2 : seed.row1 - 1;
        if (end < start) {
            return;
        }
        const std::vector<core::CellValue> series
            = core::extrapolateValues(seedValues, static_cast<std::size_t>(end - start + 1));
        int index = 0;
        for (int row = start; row <= end; ++row, ++index) {
            // The cell this target takes its shape (and value) from.
            const int sourceRow
                = down ? seed.row1 + positiveMod(row - seed.row2 - 1, seedCount) : seed.row2 - positiveMod(seed.row1 - 1 - row, seedCount);
            const core::Cell* source = table->cell(item->grid().rowIdAt(sourceRow), item->grid().colIdAt(col));
            const core::CellKey targetKey = cellKeyOf(item, row, col);
            if (!table->isComputed(row, col)) {
                core::CellValue value;
                if (index < static_cast<int>(series.size())) {
                    value = series.at(static_cast<std::size_t>(index));
                } else if (source != nullptr) {
                    value = source->value;
                }
                literals.emplace_back(targetKey, value);
            }
            const std::string styleKey = std::to_string(source != nullptr ? source->styleId : 0) + ":"
                + std::to_string(source != nullptr ? source->formatId : 0);
            styleGroups[styleKey].push_back(targetKey);
        }
    };

    const auto fillHorizontalLine = [&](int row) {
        const bool right = filled.col2 > seed.col2;
        std::vector<core::CellValue> seedValues;
        for (int col = right ? seed.col1 : seed.col2; right ? col <= seed.col2 : col >= seed.col1; col += right ? 1 : -1) {
            const core::CellValue& value = table->valueAt(row, col);
            if (!value.isEmpty()) {
                seedValues.push_back(value);
            }
        }
        const int seedCount = seed.colCount();
        const int start = right ? seed.col2 + 1 : filled.col1;
        const int end = right ? filled.col2 : seed.col1 - 1;
        if (end < start) {
            return;
        }
        const std::vector<core::CellValue> series
            = core::extrapolateValues(seedValues, static_cast<std::size_t>(end - start + 1));
        int index = 0;
        for (int col = start; col <= end; ++col, ++index) {
            const int sourceCol
                = right ? seed.col1 + positiveMod(col - seed.col2 - 1, seedCount) : seed.col2 - positiveMod(seed.col1 - 1 - col, seedCount);
            const core::Cell* source = table->cell(item->grid().rowIdAt(row), item->grid().colIdAt(sourceCol));
            const core::CellKey targetKey = cellKeyOf(item, row, col);
            if (!table->isComputed(row, col)) {
                core::CellValue value;
                if (index < static_cast<int>(series.size())) {
                    value = series.at(static_cast<std::size_t>(index));
                } else if (source != nullptr) {
                    value = source->value;
                }
                literals.emplace_back(targetKey, value);
            }
            const std::string styleKey = std::to_string(source != nullptr ? source->styleId : 0) + ":"
                + std::to_string(source != nullptr ? source->formatId : 0);
            styleGroups[styleKey].push_back(targetKey);
        }
    };

    if (vertical) {
        for (int col = seed.col1; col <= seed.col2; ++col) {
            fillVerticalLine(col);
        }
    } else {
        for (int row = seed.row1; row <= seed.row2; ++row) {
            fillHorizontalLine(row);
        }
    }

    if (!literals.empty()) {
        session_.execute(std::make_unique<app::EditCellsCommand>(std::move(literals)));
    }
    for (auto& [styleKey, keys] : styleGroups) {
        const auto separator = styleKey.find(':');
        const int styleId = std::atoi(styleKey.substr(0, separator).c_str());
        const int formatId = std::atoi(styleKey.substr(separator + 1).c_str());
        if (styleId != 0 || formatId != 0) {
            session_.execute(std::make_unique<app::SetCellStylesCommand>(std::move(keys), styleId, formatId));
        }
    }
}

} // namespace ousia::ui
