// Tests for the canvas area (ui::CanvasArea and the pieces behind it):
// selection, keyboard, cell editing, objects, the table chrome, autofill,
// zoom, tool pages and the sheet tab bar — driven through the real widget
// pipeline (QTest mouse and key events on the view's viewport).
#include <catch2/catch_all.hpp>

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "core/model/CanvasObject.h"
#include "core/model/Cell.h"
#include "core/model/Document.h"
#include "core/model/Sheet.h"
#include "core/model/Style.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"
#include "ui/CanvasObjectItem.h"
#include "ui/TableGraphicsItem.h"
#include "ui/canvas/CanvasArea.h"
#include "ui/canvas/CanvasScene.h"
#include "ui/canvas/CanvasView.h"
#include "ui/canvas/FormulaPopupEditor.h"
#include "ui/canvas/InlineCellEditor.h"
#include "ui/canvas/SheetTabBar.h"

#include <QApplication>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QStackedWidget>
#include <QTest>
#include <QToolButton>
#include <QWidget>

#include <catch2/matchers/catch_matchers_contains.hpp>

#include <memory>
#include <string>

using namespace ousia;
using namespace ousia::core;
using namespace ousia::ui;

namespace {

QApplication& testApp()
{
    static int argc = 1;
    static char name[] = "test";
    static char* argv[] = {name, nullptr};
    static QApplication application(argc, argv);
    return application;
}

// One fresh document with the starter table; the canvas area shows it.
struct Fixture {
    QApplication& app = testApp(); // first member: the QApplication exists before any widget
    app::DocumentSession session;
    CanvasArea area{session};
    EntityId sheetId = kInvalidId;
    EntityId tableId = kInvalidId;

    Fixture()
    {
        REQUIRE(session.newDocument());
        sheetId = session.model().sheets().front().id;
        REQUIRE_FALSE(session.model().sheets().front().objects.empty());
        tableId = session.model().sheets().front().objects.front()->id();
        area.resize(1100, 760);
        area.show();
        QApplication::processEvents();
    }

    CanvasView* view() const { return area.findChild<CanvasView*>("canvasView"); }
    CanvasScene* scene() const { return qobject_cast<CanvasScene*>(view()->scene()); }
    TableGraphicsItem* item() const { return scene()->tableItem(tableId); }
    Table& table() { return *session.model().tableById(tableId); }

    const Cell* cell(int row, int col)
    {
        return table().cell(table().rowIdAt(row), table().colIdAt(col));
    }

    // Viewport point of the centre of a cell of the starter table.
    QPoint cellPoint(int row, int col)
    {
        return view()->mapFromScene(item()->mapToScene(item()->cellRect(row, col).center()));
    }

    QPoint itemPoint(const QPointF& local) const { return view()->mapFromScene(item()->mapToScene(local)); }

    void clickCell(int row, int col, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        QTest::mouseClick(view()->viewport(), Qt::LeftButton, modifiers, cellPoint(row, col));
        QApplication::processEvents();
    }

    void putValue(int row, int col, const char* text)
    {
        REQUIRE(area.commitCellText(tableId, row, col, QString::fromUtf8(text)));
        QApplication::processEvents();
    }

    InlineCellEditor* inlineEditor() const { return area.findChild<InlineCellEditor*>("inlineCellEditor"); }
    FormulaPopupEditor* formulaEditor() const { return area.findChild<FormulaPopupEditor*>("formulaEditor"); }

    EntityId addTextBox(const char* name, const Rect& bounds, const char* text = "hello")
    {
        auto box = std::make_unique<TextBox>(kInvalidId, sheetId, name);
        box->setBounds(bounds);
        box->text = text;
        session.execute(std::make_unique<app::AddObjectCommand>(std::move(box)));
        const EntityId added = session.model().sheets().front().objects.back()->id();
        QApplication::processEvents();
        return added;
    }

    EntityId addTable(const char* name, double x, double y, int rows, int cols)
    {
        auto built = app::makeTable(session.model(), sheetId, name, x, y, rows, cols);
        session.execute(std::make_unique<app::AddObjectCommand>(std::move(built)));
        QApplication::processEvents();
        return session.model().sheets().front().objects.back()->id();
    }
};

void dragViewport(Fixture& f, const QPoint& from, const QPoint& to)
{
    QTest::mousePress(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier, from);
    QApplication::processEvents();
    QTest::mouseMove(f.view()->viewport(), to);
    QApplication::processEvents();
    QTest::mouseRelease(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier, to);
    QApplication::processEvents();
}

} // namespace

// ---- selecting cells -----------------------------------------------------------------------

TEST_CASE("clicking a cell selects and activates the table", "[canvas][selection]")
{
    Fixture f;
    f.clickCell(1, 1);

    const SelectionState& selection = f.area.selection();
    REQUIRE(selection.hasTableFocus());
    REQUIRE(selection.activeTable == f.tableId);
    REQUIRE(selection.cells.has_value());
    CHECK(selection.cells->row1 == 1);
    CHECK(selection.cells->col1 == 1);
    CHECK(selection.currentRow == 1);
    CHECK(selection.currentCol == 1);
    CHECK(f.item()->isActive());
}

TEST_CASE("clicking a cell of another table moves the activation", "[canvas][selection]")
{
    Fixture f;
    const EntityId second = f.addTable("第二", 600.0, 500.0, 4, 2);
    TableGraphicsItem* secondItem = f.scene()->tableItem(second);
    REQUIRE(secondItem != nullptr);

    f.clickCell(1, 1);
    REQUIRE(f.item()->isActive());

    const QPoint point = f.view()->mapFromScene(secondItem->mapToScene(secondItem->cellRect(1, 0).center()));
    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QApplication::processEvents();

    CHECK(f.area.selection().activeTable == second);
    CHECK_FALSE(f.item()->isActive());
    CHECK(secondItem->isActive());
}

TEST_CASE("shift-click extends the cell selection", "[canvas][selection]")
{
    Fixture f;
    f.clickCell(1, 1);
    f.clickCell(3, 2, Qt::ShiftModifier);

    REQUIRE(f.area.selection().cells.has_value());
    CHECK(f.area.selection().cells->row1 == 1);
    CHECK(f.area.selection().cells->col1 == 1);
    CHECK(f.area.selection().cells->row2 == 3);
    CHECK(f.area.selection().cells->col2 == 2);
    CHECK(f.area.selection().anchorRow == 1);
    CHECK(f.area.selection().anchorCol == 1);
}

TEST_CASE("a strip click selects the whole column or row", "[canvas][selection]")
{
    Fixture f;
    f.clickCell(1, 1); // activate the table first

    // The column strip sits above the cells; click the strip cell of column 2.
    const QRectF axis = f.item()->columnAxisRect();
    const double left = f.item()->columnLeft(2);
    const double width = f.item()->columnWidth(2);
    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier,
        f.itemPoint(QPointF(left + width / 2.0, axis.center().y())));
    QApplication::processEvents();

    REQUIRE(f.area.selection().cells.has_value());
    CHECK(f.area.selection().cells->row1 == 0);
    CHECK(f.area.selection().cells->row2 == f.table().rowCount() - 1);
    CHECK(f.area.selection().cells->col1 == 2);
    CHECK(f.area.selection().cells->col2 == 2);

    // Rows: the strip of numbers sits left of the cells.
    const QRectF rowAxis = f.item()->rowAxisRect();
    const double top = f.item()->rowTop(3);
    const double height = f.item()->rowHeight(3);
    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier,
        f.itemPoint(QPointF(rowAxis.center().x(), top + height / 2.0)));
    QApplication::processEvents();

    REQUIRE(f.area.selection().cells.has_value());
    CHECK(f.area.selection().cells->row1 == 3);
    CHECK(f.area.selection().cells->row2 == 3);
    CHECK(f.area.selection().cells->col1 == 0);
    CHECK(f.area.selection().cells->col2 == f.table().colCount() - 1);
}

TEST_CASE("clicking the empty canvas clears the selection", "[canvas][selection]")
{
    Fixture f;
    f.clickCell(1, 1);
    REQUIRE(f.area.selection().hasTableFocus());

    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(6, 600));
    QApplication::processEvents();

    CHECK_FALSE(f.area.selection().hasTableFocus());
    CHECK(f.area.selection().objects.empty());
    CHECK_FALSE(f.item()->isActive());
}

// ---- keyboard ------------------------------------------------------------------------------

TEST_CASE("arrow keys move the current cell and shift-arrow extends", "[canvas][keyboard]")
{
    Fixture f;
    f.clickCell(2, 1);

    QTest::keyClick(f.view()->viewport(), Qt::Key_Down);
    QApplication::processEvents();
    CHECK(f.area.selection().currentRow == 3);
    CHECK(f.area.selection().currentCol == 1);
    CHECK(f.area.selection().cells->row1 == 3);
    CHECK(f.area.selection().cells->row2 == 3);

    // The move above collapsed the selection to the new cell, so the
    // extension starts from there (as in every spreadsheet).
    QTest::keyClick(f.view()->viewport(), Qt::Key_Right, Qt::ShiftModifier);
    QApplication::processEvents();
    CHECK(f.area.selection().anchorRow == 3);
    CHECK(f.area.selection().anchorCol == 1);
    CHECK(f.area.selection().cells->row1 == 3);
    CHECK(f.area.selection().cells->row2 == 3);
    CHECK(f.area.selection().cells->col1 == 1);
    CHECK(f.area.selection().cells->col2 == 2);

    // Shift+arrow from a plain click keeps the anchor the click set.
    f.clickCell(2, 1);
    QTest::keyClick(f.view()->viewport(), Qt::Key_Down, Qt::ShiftModifier);
    QApplication::processEvents();
    CHECK(f.area.selection().anchorRow == 2);
    CHECK(f.area.selection().cells->row1 == 2);
    CHECK(f.area.selection().cells->row2 == 3);
}

TEST_CASE("tab wraps and adds a row at the end", "[canvas][keyboard]")
{
    Fixture f;
    const int rows = f.table().rowCount();
    f.clickCell(rows - 1, f.table().colCount() - 1);

    QTest::keyClick(f.view()->viewport(), Qt::Key_Tab);
    QApplication::processEvents();

    CHECK(f.table().rowCount() == rows + 1);
    CHECK(f.area.selection().currentRow == rows);
    CHECK(f.area.selection().currentCol == 0);
}

TEST_CASE("delete empties the selected cells, styles stay", "[canvas][keyboard]")
{
    Fixture f;
    f.putValue(1, 1, "42");
    CellStyle style;
    style.bold = true;
    const std::int32_t styleId = f.session.model().internStyle(style);
    const CellKey key{f.tableId, f.table().rowIdAt(1), f.table().colIdAt(1)};
    REQUIRE(f.session.execute(std::make_unique<app::SetCellStylesCommand>(std::vector{key}, styleId, -1)));

    f.clickCell(1, 1);
    QTest::keyClick(f.view()->viewport(), Qt::Key_Delete);
    QApplication::processEvents();

    const Cell* cleared = f.cell(1, 1);
    REQUIRE(cleared != nullptr);
    CHECK(cleared->value.isEmpty());
    CHECK(cleared->styleId == styleId);
}

// ---- typing and the editors ----------------------------------------------------------------

TEST_CASE("typing a number and enter stores it and moves down", "[canvas][editing]")
{
    Fixture f;
    f.clickCell(1, 0);
    // The first character starts the edit; the rest go to the editor.
    QTest::keyClicks(f.view()->viewport(), "1");
    QApplication::processEvents();
    InlineCellEditor* editor = f.inlineEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->isEditing());

    QTest::keyClicks(editor, "23");
    QTest::keyClick(editor, Qt::Key_Return);
    QApplication::processEvents();

    const Cell* stored = f.cell(1, 0);
    REQUIRE(stored != nullptr);
    CHECK(stored->value.type() == CellValueType::Number);
    CHECK(stored->value.number() == Catch::Approx(123.0));
    CHECK(f.area.selection().currentRow == 2);
    CHECK(f.area.selection().currentCol == 0);
    CHECK_FALSE(f.area.isEditing());
}

TEST_CASE("typing text and enter stores the text", "[canvas][editing]")
{
    Fixture f;
    f.clickCell(2, 1);
    QTest::keyClicks(f.view()->viewport(), "t");
    QApplication::processEvents();
    InlineCellEditor* editor = f.inlineEditor();
    REQUIRE(editor != nullptr);

    QTest::keyClicks(editor, "ext");
    QTest::keyClick(editor, Qt::Key_Return);
    QApplication::processEvents();

    const Cell* stored = f.cell(2, 1);
    REQUIRE(stored != nullptr);
    CHECK(stored->value.type() == CellValueType::String);
    CHECK(stored->value.text() == "text");
}

TEST_CASE("escape cancels an edit and leaves the value", "[canvas][editing]")
{
    Fixture f;
    f.putValue(1, 1, "keep");
    f.clickCell(1, 1);
    QTest::keyClicks(f.view()->viewport(), "c");
    QApplication::processEvents();
    InlineCellEditor* editor = f.inlineEditor();
    REQUIRE(editor != nullptr);

    QTest::keyClicks(editor, "hanged");
    QTest::keyClick(editor, Qt::Key_Escape);
    QApplication::processEvents();

    CHECK_FALSE(f.area.isEditing());
    const Cell* stored = f.cell(1, 1);
    REQUIRE(stored != nullptr);
    CHECK(stored->value.text() == "keep");
    CHECK(f.session.canUndo()); // the original value is still one undo step
}

TEST_CASE("f2 and enter start an edit of the current cell", "[canvas][editing]")
{
    Fixture f;
    f.putValue(1, 0, "123");
    f.clickCell(1, 0);
    QApplication::processEvents();
    // The click committed nothing; drop the editor that typing could leave.
    f.area.finishEditing(false);

    QTest::keyClick(f.view()->viewport(), Qt::Key_F2);
    QApplication::processEvents();
    InlineCellEditor* editor = f.inlineEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->isEditing());
    CHECK(editor->text() == "123");
    f.area.finishEditing(false);

    QTest::keyClick(f.view()->viewport(), Qt::Key_Return);
    QApplication::processEvents();
    REQUIRE(f.area.isEditing());
    f.area.finishEditing(false);
}

TEST_CASE("double-click starts an edit", "[canvas][editing]")
{
    Fixture f;
    QTest::mouseDClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier, f.cellPoint(2, 2));
    QApplication::processEvents();
    CHECK(f.area.isEditing());
    CHECK(f.item()->isActive());
    f.area.finishEditing(false);
}

TEST_CASE("typing = opens the column formula editor and committing stores the formula", "[canvas][editing][formula]")
{
    Fixture f;
    f.putValue(1, 0, "5");
    f.clickCell(1, 1);
    QTest::keyClicks(f.view()->viewport(), "=");
    QApplication::processEvents();

    // The editor edits the column of the cell, not the cell.
    FormulaPopupEditor* editor = f.formulaEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->isEditing());
    CHECK(editor->column() == ColumnKey{f.tableId, f.table().colIdAt(1)});
    CHECK(editor->where().rowPos == 1);
    CHECK(f.area.isEditing());

    QWidget* focus = QApplication::focusWidget();
    REQUIRE(focus != nullptr);
    QTest::keyClicks(focus, "A1 + 1");
    QApplication::processEvents();
    CHECK(editor->source() == "A1 + 1");

    // Commit: ✓ or Enter emits committed; emit it directly so the test does
    // not depend on the panel's internals.
    emit editor->committed(editor->source());
    QApplication::processEvents();

    // The column has the formula; each data row of it shows what it computes.
    CHECK(f.table().cols[1].isFormula());
    CHECK(f.table().cols[1].formulaSource == "A1 + 1");
    for (int row = 1; row < f.table().rowCount(); ++row) {
        CHECK(f.table().isComputed(row, 1));
        CHECK(f.table().valueAt(row, 1).number() == Catch::Approx(6.0));
    }
    CHECK_FALSE(f.table().isComputed(0, 1)); // the header row is an ordinary cell
    CHECK_FALSE(f.area.isEditing());
}

TEST_CASE("the data rows of a formula column edit the formula of the column, not the cell", "[canvas][editing][formula]")
{
    Fixture f;
    const ColumnKey column{f.tableId, f.table().colIdAt(1)};
    REQUIRE(f.session.execute(std::make_unique<app::SetColumnFormulaCommand>(column, "A * 2")));
    f.putValue(1, 0, "2");
    CHECK(f.table().valueAt(1, 1).number() == Catch::Approx(4.0));

    int messages = 0;
    QObject::connect(&f.area, &CanvasArea::messageRaised, [&messages](const QString&) { ++messages; });

    // A character typed on a computed cell changes nothing, and says why.
    f.clickCell(2, 1);
    QTest::keyClicks(f.view()->viewport(), "7");
    QApplication::processEvents();
    CHECK(messages == 1);
    CHECK_FALSE(f.area.isEditing());
    CHECK(f.table().valueAt(2, 1).number() == Catch::Approx(0.0)); // an empty A2, times two

    // Delete leaves what the formula computes.
    f.clickCell(1, 1);
    QTest::keyClick(f.view()->viewport(), Qt::Key_Delete);
    QApplication::processEvents();
    CHECK(f.table().valueAt(1, 1).number() == Catch::Approx(4.0));
    CHECK(f.table().cols[1].isFormula());

    // "=" goes on in the formula of the column, with what the column has;
    // the preview is computed for the row the user is on.
    f.clickCell(2, 1);
    QTest::keyClicks(f.view()->viewport(), "=");
    QApplication::processEvents();
    FormulaPopupEditor* editor = f.formulaEditor();
    REQUIRE(editor != nullptr);
    REQUIRE(editor->isEditing());
    CHECK(editor->column() == column);
    CHECK(editor->source() == "A * 2");
    CHECK(editor->where().rowPos == 2);
    QWidget* focus = QApplication::focusWidget();
    REQUIRE(focus != nullptr);
    QTest::keyClick(focus, Qt::Key_Escape);
    QApplication::processEvents();
    CHECK_FALSE(f.area.isEditing());
    CHECK(f.table().cols[1].formulaSource == "A * 2"); // cancelled: nothing changed

    // F2 opens the same editor.
    QTest::keyClick(f.view()->viewport(), Qt::Key_F2);
    QApplication::processEvents();
    CHECK(editor->isEditing());
    CHECK(editor->source() == "A * 2");
    f.area.finishEditing(false);
    QApplication::processEvents();
    CHECK_FALSE(f.area.isEditing());
}

TEST_CASE("the fx badge of a formula column opens the formula of that column", "[canvas][formula]")
{
    Fixture f;
    const ColumnKey column{f.tableId, f.table().colIdAt(1)};
    REQUIRE(f.session.execute(std::make_unique<app::SetColumnFormulaCommand>(column, "A * 2")));

    // The badge sits in the strip cell at the top of the column, which the
    // table shows once it is active.
    f.clickCell(1, 0);
    const QPoint badge = f.view()->mapFromScene(f.item()->mapToScene(f.item()->formulaBadgeRect(1).center()));
    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier, badge);
    QApplication::processEvents();

    FormulaPopupEditor* editor = f.formulaEditor();
    REQUIRE(editor != nullptr);
    CHECK(editor->isEditing());
    CHECK(editor->column() == column);
    CHECK(editor->source() == "A * 2");
    // The selection shows the whole column being edited.
    REQUIRE(f.area.selection().cells.has_value());
    CHECK(f.area.selection().cells->col1 == 1);
    CHECK(f.area.selection().cells->col2 == 1);
    CHECK(f.area.selection().cells->row1 == 0);
    CHECK(f.area.selection().cells->row2 == f.table().rowCount() - 1);

    // "清除公式" turns the column back into a data column.
    QToolButton* clear = editor->findChild<QToolButton*>("formulaClear");
    REQUIRE(clear != nullptr);
    REQUIRE(clear->isEnabled());
    QTest::mouseClick(clear, Qt::LeftButton);
    QApplication::processEvents();
    CHECK_FALSE(f.table().cols[1].isFormula());
    CHECK_FALSE(f.area.isEditing());
}

// ---- objects -------------------------------------------------------------------------------

TEST_CASE("clicking a text box selects it, dragging moves it through a command", "[canvas][objects]")
{
    Fixture f;
    const EntityId box = f.addTextBox("便签", Rect{700.0, 200.0, 120.0, 60.0});
    CanvasObjectItem* item = f.scene()->objectItem(box);
    REQUIRE(item != nullptr);

    const QPoint centre = f.view()->mapFromScene(item->mapToScene(item->objectRect().center()));
    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier, centre);
    QApplication::processEvents();
    REQUIRE_THAT(f.area.selection().objects, Catch::Matchers::Contains(box));
    CHECK(item->isFrameShown());

    const Rect before = f.session.model().objectById(box)->bounds();
    dragViewport(f, centre, centre + QPoint(50, 40));
    const Rect after = f.session.model().objectById(box)->bounds();
    CHECK(after.x == Catch::Approx(before.x + 50.0).margin(1.0));
    CHECK(after.y == Catch::Approx(before.y + 40.0).margin(1.0));
    CHECK(f.session.canUndo());

    REQUIRE(f.session.undo());
    QApplication::processEvents();
    const Rect restored = f.session.model().objectById(box)->bounds();
    CHECK(restored.x == Catch::Approx(before.x).margin(1.0));
    CHECK(restored.y == Catch::Approx(before.y).margin(1.0));
}

TEST_CASE("arrow keys nudge a selected object by 1 px, shift-arrow by 10 px", "[canvas][objects]")
{
    Fixture f;
    const EntityId box = f.addTextBox("便签", Rect{700.0, 200.0, 120.0, 60.0});
    CanvasObjectItem* item = f.scene()->objectItem(box);
    const QPoint centre = f.view()->mapFromScene(item->mapToScene(item->objectRect().center()));
    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier, centre);
    QApplication::processEvents();
    REQUIRE(f.area.selection().objects.size() == 1);

    const double x0 = f.session.model().objectById(box)->x();
    QTest::keyClick(f.view()->viewport(), Qt::Key_Right);
    QApplication::processEvents();
    CHECK(f.session.model().objectById(box)->x() == Catch::Approx(x0 + 1.0));

    QTest::keyClick(f.view()->viewport(), Qt::Key_Right, Qt::ShiftModifier);
    QApplication::processEvents();
    CHECK(f.session.model().objectById(box)->x() == Catch::Approx(x0 + 11.0));
}

TEST_CASE("delete removes a selected object, undo brings it back", "[canvas][objects]")
{
    Fixture f;
    const EntityId box = f.addTextBox("便签", Rect{700.0, 200.0, 120.0, 60.0});
    CanvasObjectItem* item = f.scene()->objectItem(box);
    const QPoint centre = f.view()->mapFromScene(item->mapToScene(item->objectRect().center()));
    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier, centre);
    QApplication::processEvents();
    REQUIRE(f.area.selection().objects.size() == 1);

    QTest::keyClick(f.view()->viewport(), Qt::Key_Delete);
    QApplication::processEvents();
    CHECK(f.session.model().objectById(box) == nullptr);
    CHECK(f.area.selection().objects.empty());

    REQUIRE(f.session.undo());
    QApplication::processEvents();
    CHECK(f.session.model().objectById(box) != nullptr);
    CHECK(f.scene()->objectItem(box) != nullptr);
}

// ---- the table chrome ----------------------------------------------------------------------

TEST_CASE("dragging the move handle moves the table through a command", "[canvas][chrome]")
{
    Fixture f;
    f.clickCell(1, 1); // the chrome only shows while the table is active

    const QPointF handle = f.item()->moveHandleRect().center();
    const QPoint from = f.itemPoint(handle);
    const double x0 = f.table().x();
    const double y0 = f.table().y();
    dragViewport(f, from, from + QPoint(30, 20));

    CHECK(f.table().x() == Catch::Approx(x0 + 30.0).margin(1.0));
    CHECK(f.table().y() == Catch::Approx(y0 + 20.0).margin(1.0));
    CHECK(f.session.canUndo());

    REQUIRE(f.session.undo());
    QApplication::processEvents();
    CHECK(f.table().x() == Catch::Approx(x0).margin(1.0));
    CHECK(f.table().y() == Catch::Approx(y0).margin(1.0));
}

TEST_CASE("dragging a column divider resizes the column", "[canvas][chrome]")
{
    Fixture f;
    f.clickCell(1, 1);
    const double width0 = f.table().cols.at(0).width;

    const QPointF divider(f.item()->columnLeft(1), f.item()->columnAxisRect().center().y());
    dragViewport(f, f.itemPoint(divider), f.itemPoint(divider) + QPoint(30, 0));

    CHECK(f.table().cols.at(0).width == Catch::Approx(width0 + 30.0).margin(1.0));
    CHECK(f.session.canUndo());

    REQUIRE(f.session.undo());
    QApplication::processEvents();
    CHECK(f.table().cols.at(0).width == Catch::Approx(width0).margin(1.0));
}

TEST_CASE("the add handles add one column and one row on click", "[canvas][chrome]")
{
    Fixture f;
    f.clickCell(1, 1);
    const int cols = f.table().colCount();
    const int rows = f.table().rowCount();

    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier,
        f.itemPoint(f.item()->addColumnHandleRect().center()));
    QApplication::processEvents();
    CHECK(f.table().colCount() == cols + 1);

    QTest::mouseClick(f.view()->viewport(), Qt::LeftButton, Qt::NoModifier,
        f.itemPoint(f.item()->addRowHandleRect().center()));
    QApplication::processEvents();
    CHECK(f.table().rowCount() == rows + 1);
}

// ---- autofill ------------------------------------------------------------------------------

TEST_CASE("the autofill handle continues a numeric series", "[canvas][autofill]")
{
    Fixture f;
    f.putValue(1, 0, "1");
    f.putValue(2, 0, "2");
    f.clickCell(1, 0);
    f.clickCell(2, 0, Qt::ShiftModifier);
    REQUIRE(f.area.selection().cells.has_value());
    CHECK(f.area.selection().cells->row2 == 2);

    // The yellow handle sits on the bottom-right corner of the selection.
    const CellRange selection = f.area.selection().cells->normalized();
    const QPointF handle = f.item()->mapToScene(f.item()->rangeRect(selection).bottomRight());
    const QPoint from = f.view()->mapFromScene(handle);
    dragViewport(f, from, f.cellPoint(4, 0));

    const Cell* third = f.cell(3, 0);
    REQUIRE(third != nullptr);
    CHECK(third->value.type() == CellValueType::Number);
    CHECK(third->value.number() == Catch::Approx(3.0));
    const Cell* fourth = f.cell(4, 0);
    REQUIRE(fourth != nullptr);
    CHECK(fourth->value.number() == Catch::Approx(4.0));
}

TEST_CASE("the autofill handle fills data columns and leaves formula columns to their formula", "[canvas][autofill]")
{
    Fixture f;
    const ColumnKey column{f.tableId, f.table().colIdAt(1)};
    REQUIRE(f.session.execute(std::make_unique<app::SetColumnFormulaCommand>(column, "A * 2")));
    f.putValue(1, 0, "2");
    CHECK(f.table().valueAt(1, 1).number() == Catch::Approx(4.0));

    // Down the data column: the series goes on, and the formula column
    // computes what the new row holds.
    f.clickCell(1, 0);
    const CellRange one{1, 0, 1, 0};
    const QPointF handle = f.item()->mapToScene(f.item()->rangeRect(one).bottomRight());
    dragViewport(f, f.view()->mapFromScene(handle), f.cellPoint(2, 0));
    CHECK(f.table().valueAt(2, 0).number() == Catch::Approx(2.0));
    CHECK(f.table().valueAt(2, 1).number() == Catch::Approx(4.0));
    CHECK(f.table().isComputed(2, 1));

    // Across into the formula column: its data rows are the formula's, so
    // nothing is written there; they show what the formula computes.
    f.clickCell(1, 0);
    f.clickCell(2, 0, Qt::ShiftModifier);
    REQUIRE(f.area.selection().cells.has_value());
    const CellRange seed = f.area.selection().cells->normalized();
    const QPointF corner = f.item()->mapToScene(f.item()->rangeRect(seed).bottomRight());
    dragViewport(f, f.view()->mapFromScene(corner), f.cellPoint(2, 1));
    CHECK(f.table().cols[1].formulaSource == "A * 2");
    CHECK(f.table().valueAt(1, 1).number() == Catch::Approx(4.0));
    CHECK(f.table().valueAt(2, 1).number() == Catch::Approx(4.0));
}
// ---- cell controls -------------------------------------------------------------------------

TEST_CASE("clicking a checkbox toggles the value", "[canvas][controls]")
{
    Fixture f;
    CellFormat format = CellFormat::defaultsFor(FormatKind::Checkbox);
    const std::int32_t formatId = f.session.model().internFormat(format);
    const CellKey key{f.tableId, f.table().rowIdAt(1), f.table().colIdAt(2)};
    REQUIRE(f.session.execute(std::make_unique<app::SetCellStylesCommand>(std::vector{key}, -1, formatId)));
    QApplication::processEvents();

    f.clickCell(1, 2);
    const Cell* after1 = f.cell(1, 2);
    REQUIRE(after1 != nullptr);
    CHECK(after1->value.type() == CellValueType::Boolean);
    CHECK(after1->value.boolean());

    f.clickCell(1, 2);
    const Cell* after2 = f.cell(1, 2);
    REQUIRE(after2 != nullptr);
    CHECK(after2->value.type() == CellValueType::Boolean);
    CHECK_FALSE(after2->value.boolean());
}

// ---- zoom ----------------------------------------------------------------------------------

TEST_CASE("zoom stays within 25 to 400 percent and reports changes", "[canvas][zoom]")
{
    Fixture f;
    int events = 0;
    QObject::connect(&f.area, &CanvasArea::zoomChanged, [&events](int) { ++events; });

    f.area.setZoomPercent(50);
    CHECK(f.area.zoomPercent() == 50);
    CHECK(events == 1);

    f.area.setZoomPercent(5);
    CHECK(f.area.zoomPercent() == 25);
    f.area.setZoomPercent(9999);
    CHECK(f.area.zoomPercent() == 400);

    f.area.setZoomPercent(100);
    f.area.zoomIn();
    CHECK(f.area.zoomPercent() == 110);
    f.area.zoomOut();
    CHECK(f.area.zoomPercent() == 100);
    CHECK(events == 6);
}

TEST_CASE("zoomToFit makes the content visible", "[canvas][zoom]")
{
    Fixture f;
    f.addTextBox("远处", Rect{3000.0, 2500.0, 200.0, 120.0});
    f.area.setZoomPercent(100);
    f.area.zoomToFit();
    QApplication::processEvents();

    const QRectF visible = f.area.visibleSceneRect();
    const QRectF bounds = f.scene()->documentBounds();
    CHECK(visible.contains(bounds.center()));
    CHECK(visible.right() >= bounds.right() - 1.0);
}

// ---- tools and sheets ----------------------------------------------------------------------

TEST_CASE("showTool and showSheet switch pages and report", "[canvas][tools]")
{
    Fixture f;
    auto page = std::make_unique<QWidget>();
    QPointer<QWidget> pagePtr(page.get());
    f.area.addToolPage(QStringLiteral("工具"), page.release());

    int toolEvents = 0;
    int sheetEvents = 0;
    QObject::connect(&f.area, &CanvasArea::toolShown, [&toolEvents](int) { ++toolEvents; });
    QObject::connect(&f.area, &CanvasArea::currentSheetChanged, [&sheetEvents](EntityId) { ++sheetEvents; });

    f.area.showTool(0);
    CHECK(f.area.currentTool() == 0);
    CHECK(f.area.currentSheet() == kInvalidId);
    CHECK(toolEvents == 1);
    CHECK(f.area.findChild<QStackedWidget*>("pages")->currentWidget() == pagePtr);

    f.area.showSheet(f.sheetId);
    CHECK(f.area.currentSheet() == f.sheetId);
    CHECK(f.area.currentTool() == -1);
    CHECK(sheetEvents >= 1);
}

TEST_CASE("focusCell scrolls a distant cell into the viewport", "[canvas][navigation]")
{
    Fixture f;
    const EntityId far = f.addTable("远处", 5000.0, 4000.0, 4, 2);
    f.area.focusCell(far, 1, 1);
    QApplication::processEvents();

    const TableGraphicsItem* farItem = f.scene()->tableItem(far);
    REQUIRE(farItem != nullptr);
    const QPointF centre = farItem->mapToScene(farItem->cellRect(1, 1).center());
    const QPoint onViewport = f.view()->mapFromScene(centre);
    CHECK(f.view()->viewport()->rect().contains(onViewport));
    CHECK(f.area.selection().activeTable == far);
}

TEST_CASE("setSelection scrolls the target into the viewport", "[canvas][navigation]")
{
    Fixture f;
    const EntityId far = f.addTable("远处", 5000.0, 4000.0, 4, 2);
    SelectionState next;
    next.activeTable = far;
    next.cells = CellRange::cell(2, 1);
    next.anchorRow = 2;
    next.anchorCol = 1;
    next.currentRow = 2;
    next.currentCol = 1;
    f.area.setSelection(next);
    QApplication::processEvents();

    const TableGraphicsItem* farItem = f.scene()->tableItem(far);
    REQUIRE(farItem != nullptr);
    const QPoint onViewport = f.view()->mapFromScene(farItem->mapToScene(farItem->cellRect(2, 1).center()));
    CHECK(f.view()->viewport()->rect().contains(onViewport));
    CHECK(f.area.selection().cells.has_value());
    CHECK(f.area.selection().cells->row1 == 2);
}

TEST_CASE("freePosition returns a spot that covers no item", "[canvas][navigation]")
{
    Fixture f;
    f.addTextBox("占据", Rect{300.0, 300.0, 200.0, 120.0});
    const QPointF spot = f.area.freePosition(QSizeF(150.0, 100.0));
    const QRectF rect(spot, QSizeF(150.0, 100.0));
    bool hits = false;
    for (QGraphicsItem* item : f.scene()->documentItems()) {
        if (item->sceneBoundingRect().intersects(rect)) {
            hits = true;
        }
    }
    CHECK_FALSE(hits);
}

// ---- the sheet tab bar ---------------------------------------------------------------------

TEST_CASE("the plus button asks for a new sheet", "[canvas][tabs]")
{
    Fixture f;
    SheetTabBar* bar = f.area.findChild<SheetTabBar*>("sheetTabs");
    REQUIRE(bar != nullptr);
    QToolButton* plus = bar->findChild<QToolButton*>("newSheetButton");
    REQUIRE(plus != nullptr);

    int requests = 0;
    QObject::connect(bar, &SheetTabBar::newSheetRequested, [&requests] { ++requests; });
    QTest::mouseClick(plus, Qt::LeftButton);
    QApplication::processEvents();
    CHECK(requests == 1);
}

TEST_CASE("a sheet added by command shows up as a tab after reload", "[canvas][tabs]")
{
    Fixture f;
    SheetTabBar* bar = f.area.findChild<SheetTabBar*>("sheetTabs");
    REQUIRE(bar != nullptr);
    const int widthBefore = bar->sizeHint().width();

    f.session.execute(std::make_unique<app::AddSheetCommand>("新表"));
    bar->reload();
    QApplication::processEvents();
    CHECK(bar->sizeHint().width() > widthBefore);
}

TEST_CASE("inserting a row above keeps the selection on the same cells", "[canvas][selection][structure]")
{
    Fixture f;
    f.putValue(2, 1, "目标");
    f.clickCell(2, 1);
    REQUIRE(f.area.selection().cells.has_value());

    f.session.execute(std::make_unique<app::InsertRowsCommand>(f.tableId, 2, 1));
    QApplication::processEvents();

    REQUIRE(f.area.selection().cells.has_value());
    CHECK(f.area.selection().cells->row1 == 3);
    CHECK(f.area.selection().cells->row2 == 3);
    CHECK(f.area.selection().currentRow == 3);
    // The selected cell still shows the value it had.
    const Cell* moved = f.cell(3, 1);
    REQUIRE(moved != nullptr);
    CHECK(moved->value.text() == "目标");
}
