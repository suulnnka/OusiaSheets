// Integration tests of the application window: the menu, the toolbar and the
// canvas drive one document through the session — what a user does, with real
// key and mouse events and the actions found by their object names. With
// OUSIA_SCREENSHOT_DIR set, the states along the way are saved as PNGs too
// (they are what the design was checked against).

#include <catch2/catch_all.hpp>

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "core/model/Chart.h"
#include "core/model/Document.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "ui/MainWindow.h"
#include "ui/CanvasObjectItem.h"
#include "ui/TableGraphicsItem.h"
#include "ui/canvas/CanvasArea.h"
#include "ui/canvas/CanvasScene.h"
#include "ui/canvas/CanvasView.h"
#include "ui/canvas/FormulaPopupEditor.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDir>
#include <QGraphicsView>
#include <QLabel>
#include <QLineEdit>
#include <QTabWidget>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTest>
#include <QToolButton>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace ousia;
using namespace ousia::core;
using ousia::ui::CellRange;
using ousia::ui::SelectionState;

namespace {

// The one application of the process; the offscreen platform is set by CTest.
QApplication& application()
{
    static int argc = 1;
    static char name[] = "test";
    static char* argv[] = {name, nullptr};
    static QApplication app(argc, argv);
    return app;
}

// The document of the mockups: a monthly summary with formulas and a totals
// row, a chart of it, a table with the interactive cell controls, a text box
// and a shape.
struct Window {
    app::DocumentSession session;
    std::unique_ptr<ousia::ui::MainWindow> window;
    QGraphicsView* view = nullptr;
    std::filesystem::path shots;
    EntityId sheetId = kInvalidId;
    EntityId summaryId = kInvalidId;

    explicit Window()
    {
        application();
        REQUIRE(session.newDocument());
        window = std::make_unique<ousia::ui::MainWindow>(session);
        window->resize(1440, 900);
        window->show();
        process();
        view = window->findChild<QGraphicsView*>("canvasView");
        REQUIRE(view != nullptr);
        sheetId = window->canvas().currentSheet();
        const char* directory = std::getenv("OUSIA_SCREENSHOT_DIR");
        if (directory != nullptr) {
            shots = std::filesystem::path(directory);
            std::filesystem::create_directories(shots);
        }
    }

    void process() { QApplication::processEvents(); }
    // Where keys go while the user edits: the open cell editor, the code
    // area of the open formula editor, and the canvas viewport otherwise.
    QWidget* keys() const
    {
        if (QWidget* editor = window->findChild<QWidget*>("inlineCellEditor"); editor != nullptr && editor->isVisible()) {
            return editor;
        }
        if (QWidget* code = window->findChild<QWidget*>("formulaCode"); code != nullptr && code->isVisible()) {
            return code;
        }
        return view->viewport();
    }
    // Types ASCII text, as QTest does; anything else goes through put(). The
    // first character reaches the canvas and opens the editor, the rest go
    // to the editor, as they do while it has the focus.
    void type(const char* text)
    {
        const std::string characters(text);
        for (const char character : characters) {
            const std::string one(1, character);
            QTest::keyClicks(keys(), one.c_str());
            process();
        }
    }
    void key(Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        QTest::keyClick(keys(), key, modifiers);
        process();
    }
    // Runs a menu or toolbar action; it has to exist and be enabled.
    void trigger(const char* name)
    {
        QAction* found = window->action(QLatin1String(name));
        REQUIRE(found != nullptr);
        INFO("action " << name << " is disabled");
        REQUIRE(found->isEnabled());
        found->trigger();
        process();
    }
    // Saves the window as <name>.png when a directory was asked for.
    void shot(const char* name)
    {
        if (shots.empty()) {
            return;
        }
        process();
        REQUIRE(window->grab().save(QString::fromStdString((shots / (std::string(name) + ".png")).string())));
    }

    ousia::ui::CanvasScene* scene() const { return qobject_cast<ousia::ui::CanvasScene*>(view->scene()); }
    // The sheet on the canvas right now.
    const core::Sheet& sheet() const { return *session.model().sheetById(window->canvas().currentSheet()); }
    template <class T>
    std::vector<const T*> objects() const
    {
        std::vector<const T*> found;
        for (const auto& object : sheet().objects) {
            if (const auto* typed = dynamic_cast<const T*>(object.get())) {
                found.push_back(typed);
            }
        }
        return found;
    }
    EntityId starterId() const { return session.model().grids().front()->id(); }
    QPoint cellPoint(EntityId tableId, int row, int col)
    {
        ousia::ui::TableGraphicsItem* item = scene()->tableItem(tableId);
        REQUIRE(item != nullptr);
        return view->mapFromScene(item->mapToScene(item->cellRect(row, col).center()));
    }
    void clickCell(EntityId tableId, int row, int col, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        QTest::mouseClick(view->viewport(), Qt::LeftButton, modifiers, cellPoint(tableId, row, col));
        process();
    }
    // A point of the active table's chrome, in viewport coordinates.
    QPoint chromePoint(EntityId tableId, const QPointF& itemLocal)
    {
        ousia::ui::TableGraphicsItem* item = scene()->tableItem(tableId);
        REQUIRE(item != nullptr);
        return view->mapFromScene(item->mapToScene(itemLocal));
    }
    // The right click itself; a popup menu it opens is closed again.
    void rightClick(const QPoint& point)
    {
        QContextMenuEvent event(QContextMenuEvent::Mouse, point, view->viewport()->mapToGlobal(point));
        QApplication::sendEvent(view->viewport(), &event);
        process();
        if (QWidget* popup = QApplication::activePopupWidget()) {
            popup->close();
            process();
        }
    }
    void put(EntityId tableId, int row, int col, const char* text)
    {
        REQUIRE(window->canvas().commitCellText(tableId, row, col, QString::fromUtf8(text)));
        process();
    }
    std::string textAt(EntityId tableId, int row, int col) const
    {
        return session.model().tableById(tableId)->valueAt(row, col).toPlainString();
    }
    // The content of the mockups: the monthly summary with its chart, a table
    // with the cell controls, a text box and a shape.
    void buildDemo()
    {
        const EntityId table = starterId();
        put(table, 0, 0, "月份");
        put(table, 0, 1, "收入");
        put(table, 0, 2, "支出");
        put(table, 1, 0, "1月");
        put(table, 2, 0, "2月");
        put(table, 3, 0, "3月");
        put(table, 4, 0, "4月");
        put(table, 1, 1, "10500");
        put(table, 2, 1, "11200");
        put(table, 3, 1, "12800");
        put(table, 4, 1, "13700");
        put(table, 1, 2, "7200");
        put(table, 2, 2, "7500");
        put(table, 3, 2, "8100");
        put(table, 4, 2, "8600");
        put(table, 5, 0, "合计");
        summaryId = table;
        REQUIRE(session.execute(std::make_unique<app::RenameObjectCommand>(summaryId, "月度汇总")));
        // The totals are the table's footer row.
        SelectionState totals;
        totals.activeTable = summaryId;
        totals.cells = CellRange{5, 0, 5, 2};
        window->canvas().setSelection(totals);
        trigger("toFooterRows");
        // A footer row takes no formula (doc 01 section 5): its totals are values.
        put(table, 5, 1, "48200");
        put(table, 5, 2, "31400");
        // What a month leaves is a formula of its column: every data row of
        // the column is computed from the row it is in.
        REQUIRE(session.execute(std::make_unique<app::InsertColumnsCommand>(table, 3, 1)));
        put(table, 0, 3, "结余");
        REQUIRE(session.execute(std::make_unique<app::SetColumnFormulaCommand>(
            ColumnKey{table, session.model().tableById(table)->colIdAt(3)}, "收入 - 支出")));
        put(table, 5, 3, "16800");

        // The chart reads the months, the totals left out.
        SelectionState data;
        data.activeTable = summaryId;
        data.cells = CellRange{0, 0, 4, 2};
        window->canvas().setSelection(data);
        trigger("insertChart");

        // A second table with the cell controls, below the first.
        trigger("insertTable");
        const Table* controls = [&] {
            for (const Table* candidate : objects<Table>()) {
                if (candidate->id() != summaryId) {
                    return candidate;
                }
            }
            return static_cast<const Table*>(nullptr);
        }();
        REQUIRE(controls != nullptr);
        const EntityId id = controls->id();
        window->canvas().focusCell(id, 0, 1);
        trigger("insertRowsBelow");
        trigger("insertColsRight");
        REQUIRE(session.execute(std::make_unique<app::SetTableOptionsCommand>(id, [&] {
            Table::Options options = session.model().tableById(id)->options;
            options.footerRows = 0;
            return options;
        }())));
        put(id, 0, 0, "任务");
        put(id, 0, 1, "完成");
        put(id, 0, 2, "优先级");
        put(id, 0, 3, "进度");
        put(id, 1, 0, "整理预算");
        put(id, 2, 0, "核对发票");
        put(id, 3, 0, "季度汇报");
        put(id, 1, 1, "true");
        put(id, 2, 1, "true");
        put(id, 1, 3, "0.6");
        put(id, 2, 3, "0.35");
        put(id, 3, 3, "0.8");
        // The format of a cell makes it a check box, a star rating or a slider.
        std::vector<CellKey> checkBoxes;
        std::vector<CellKey> stars;
        std::vector<CellKey> sliders;
        const Table& grid = *session.model().tableById(id);
        for (int row = 1; row <= 3; ++row) {
            checkBoxes.emplace_back(CellKey{id, grid.rowIdAt(row), grid.colIdAt(1)});
            stars.emplace_back(CellKey{id, grid.rowIdAt(row), grid.colIdAt(2)});
            sliders.emplace_back(CellKey{id, grid.rowIdAt(row), grid.colIdAt(3)});
        }
        const std::int32_t checkBoxFormat = session.model().internFormat(CellFormat::defaultsFor(FormatKind::Checkbox));
        const std::int32_t starFormat = session.model().internFormat(CellFormat::defaultsFor(FormatKind::StarRating));
        const std::int32_t sliderFormat = session.model().internFormat(CellFormat::defaultsFor(FormatKind::Slider));
        REQUIRE(session.execute(std::make_unique<app::SetCellStylesCommand>(checkBoxes, 0, checkBoxFormat)));
        REQUIRE(session.execute(std::make_unique<app::SetCellStylesCommand>(stars, 0, starFormat)));
        REQUIRE(session.execute(std::make_unique<app::SetCellStylesCommand>(sliders, 0, sliderFormat)));
        REQUIRE(session.execute(std::make_unique<app::RenameObjectCommand>(id, "任务与指标")));
        const Table* summary = session.model().tableById(summaryId);
        REQUIRE(session.execute(std::make_unique<app::SetObjectBoundsCommand>(std::vector<std::pair<EntityId, Rect>>{
            {id, Rect{summary->x() + 30.0, summary->y() + summary->height() + 120.0, grid.width(), grid.height()}}})));
        // The chart goes beside the summary.
        const Chart* chart = objects<Chart>().front();
        REQUIRE(session.execute(std::make_unique<app::SetObjectBoundsCommand>(std::vector<std::pair<EntityId, Rect>>{
            {chart->id(), Rect{summary->x() + summary->width() + 220.0, summary->y() + 120.0, 440.0, 300.0}}})));

        // A text box and a shape.
        trigger("insertText");
        trigger("insertShape:rounded_rect");
        process();
    }
};

} // namespace

// ---- typing ----------------------------------------------------------------------------------

TEST_CASE("Typing on the canvas reaches the document, the summary bar and the undo stack", "[ui][window]")
{
    Window w;
    const EntityId table = w.starterId();
    w.clickCell(table, 1, 1);
    w.type("1200");
    w.key(Qt::Key_Return);
    w.type("1350");
    w.key(Qt::Key_Return);
    w.type("text");
    w.key(Qt::Key_Return);
    CHECK(w.textAt(table, 1, 1) == "1200");
    CHECK(w.textAt(table, 2, 1) == "1350");
    CHECK(w.textAt(table, 3, 1) == "text");
    CHECK(w.session.canUndo());

    // A selection of the two numbers adds up in the status bar.
    SelectionState selection;
    selection.activeTable = table;
    selection.cells = CellRange{1, 1, 2, 1};
    selection.currentRow = 1;
    selection.currentCol = 1;
    w.window->canvas().setSelection(selection);
    w.process();
    QLabel* status = w.window->findChild<QLabel*>("selectionLabel");
    REQUIRE(status != nullptr);
    CHECK(status->text() == QString::fromUtf8("选区: B1:B2"));
    QToolButton* sum = w.window->findChild<QToolButton*>("sumFigure");
    REQUIRE(sum != nullptr);
    CHECK(sum->text() == QString::fromUtf8("求和: 2550"));

    // Three edits, three undo steps; a redo writes the newest value again.
    w.trigger("undo");
    CHECK(w.textAt(table, 3, 1).empty());
    w.trigger("undo");
    CHECK(w.textAt(table, 2, 1).empty());
    CHECK(w.textAt(table, 1, 1) == "1200");
    w.trigger("redo");
    CHECK(w.textAt(table, 2, 1) == "1350");
}

TEST_CASE("A formula typed into a data cell becomes the formula of its column", "[ui][window]")
{
    Window w;
    const EntityId table = w.starterId();
    w.put(table, 1, 1, "2");
    w.put(table, 2, 1, "3");
    // "=" in a cell of column C opens the column formula editor there.
    w.clickCell(table, 3, 2);
    w.type("=");
    w.process();
    CHECK(w.window->canvas().isEditing());
    w.type("SUM(B1:B2) * 2");
    w.key(Qt::Key_Return);
    w.process();
    const Table& grid = *w.session.model().tableById(table);
    CHECK(grid.cols[2].formulaSource == "SUM(B1:B2) * 2");
    // Every data row of the column shows what the formula computes.
    CHECK(w.textAt(table, 3, 2) == "10");
    CHECK(w.textAt(table, 1, 2) == "10");
    CHECK(w.textAt(table, 5, 2) == "10");
    CHECK_FALSE(w.window->canvas().isEditing());
    // The data rows of the column are the formula's: undo takes it back to a data column.
    REQUIRE(w.session.undo());
    CHECK_FALSE(grid.cols[2].isFormula());
    CHECK(w.textAt(table, 3, 2).empty());
    // The bold toggle acts on the current cell.
    w.window->canvas().focusCell(table, 4, 1);
    w.process();
    w.trigger("bold");
    const Cell* styled = grid.cell(grid.rowIdAt(4), grid.colIdAt(1));
    REQUIRE(styled != nullptr);
    const CellStyle* style = w.session.model().styles().find(styled->styleId);
    REQUIRE(style != nullptr);
    CHECK(style->bold);
    w.trigger("bold");
    style = w.session.model().styles().find(styled->styleId);
    CHECK((style == nullptr || !style->bold));
}

// ---- sheets, objects and the arrangement menus -----------------------------------------------

TEST_CASE("The sheet and object menus act on the canvas through the session", "[ui][window][sheets]")
{
    Window w;
    const std::size_t sheets = w.session.model().sheets().size();
    w.trigger("newSheet");
    CHECK(w.session.model().sheets().size() == sheets + 1);
    const EntityId second = w.window->canvas().currentSheet();
    CHECK(second != w.sheetId);
    w.trigger("duplicateSheet");
    CHECK(w.session.model().sheets().size() == sheets + 2);
    // The copy lies right after the sheet that was copied.
    const auto& all = w.session.model().sheets();
    CHECK(std::find_if(all.begin(), all.end(), [&](const Sheet& s) { return s.id == second; }) != all.end());

    w.trigger("insertTable");
    w.trigger("insertText");
    w.trigger("insertShape:ellipse");
    w.trigger("insertChart");
    w.process();
    CHECK(w.objects<Table>().size() == 1); // the new sheet started empty
    CHECK(w.objects<ousia::core::TextBox>().size() == 1);
    CHECK(w.objects<Chart>().size() == 1);
    CHECK(w.objects<ousia::core::Shape>().size() == 1);
}

TEST_CASE("Arranging, locking and duplicating goes through commands that undo", "[ui][window][objects]")
{
    Window w;
    w.trigger("insertText");
    w.trigger("insertShape:rect");
    w.process();
    const std::vector<const ousia::core::TextBox*> boxes = w.objects<ousia::core::TextBox>();
    REQUIRE(boxes.size() == 1);
    const EntityId box = boxes.front()->id();
    const std::vector<const ousia::core::Shape*> shapes = w.objects<ousia::core::Shape>();
    REQUIRE(shapes.size() == 1);
    const EntityId shape = shapes.front()->id();

    w.window->canvas().focusObject(box);
    w.process();
    w.trigger("sendToBack");
    const Sheet& sheet = w.sheet();
    REQUIRE(sheet.objects.size() >= 2);
    CHECK(sheet.objects.front()->id() == box);
    w.trigger("bringToFront");
    CHECK(w.sheet().objects.back()->id() == box);
    w.trigger("sendBackward");
    CHECK(w.sheet().objects.back()->id() != box);

    w.trigger("lockObjects");
    CHECK(w.session.model().objectById(box)->isLocked());
    w.trigger("unlockObjects");
    CHECK_FALSE(w.session.model().objectById(box)->isLocked());
    (void)shape;

    const std::size_t before = w.sheet().objects.size();
    w.trigger("duplicateObjects");
    CHECK(w.sheet().objects.size() == before + 1);
    CHECK(w.objects<ousia::core::TextBox>().size() == 2);
    w.trigger("undo");
    CHECK(w.sheet().objects.size() == before);
}

TEST_CASE("A right click selects what is under the cursor and asks for its menu", "[ui][window][context]")
{
    Window w;
    const EntityId table = w.starterId();
    w.clickCell(table, 1, 1);
    QSignalSpy requested(&(w.window->canvas()), &ousia::ui::CanvasArea::contextMenuRequested);
    const ousia::ui::TableGraphicsItem* item = w.scene()->tableItem(table);
    REQUIRE(item != nullptr);
    const int columns = w.session.model().tableById(table)->colCount();
    const int rows = w.session.model().tableById(table)->rowCount();

    // A cell: that cell alone.
    w.rightClick(w.cellPoint(table, 2, 1));
    CHECK(w.window->canvas().selection().cells == CellRange{2, 1, 2, 1});
    // The row strip: the whole row; the column strip: the whole column.
    w.rightClick(w.chromePoint(table, QPointF(-20.0, item->rowTop(3) + item->rowHeight(3) / 2.0)));
    CHECK(w.window->canvas().selection().cells == CellRange{3, 0, 3, columns - 1});
    w.rightClick(w.chromePoint(table, QPointF(item->columnLeft(2) + item->columnWidth(2) / 2.0, -10.0)));
    CHECK(w.window->canvas().selection().cells == CellRange{0, 2, rows - 1, 2});
    // Inside the selection: the selection stays as it is.
    w.rightClick(w.cellPoint(table, 4, 2));
    CHECK(w.window->canvas().selection().cells == CellRange{0, 2, rows - 1, 2});

    // An object of its own.
    w.trigger("insertText");
    w.process();
    const EntityId box = w.objects<ousia::core::TextBox>().front()->id();
    w.window->canvas().focusCell(table, 1, 1);
    const ousia::ui::CanvasObjectItem* boxItem = w.scene()->objectItem(box);
    REQUIRE(boxItem != nullptr);
    w.rightClick(w.view->mapFromScene(boxItem->mapToScene(boxItem->boundingRect().center())));
    CHECK(w.window->canvas().selection().objects == std::vector<EntityId>{box});
    CHECK_FALSE(w.window->canvas().selection().isCellSelection());
    // The name of a table: the table as a whole.
    const ousia::ui::TableGraphicsItem::Chrome& chrome = item->chrome();
    w.rightClick(w.chromePoint(table,
        QPointF(40.0, -(chrome.titleHeight + chrome.gap + chrome.axisHeight) + chrome.titleHeight / 2.0)));
    CHECK(w.window->canvas().selection().objects == std::vector<EntityId>{table});
    CHECK(requested.count() == 6);
}

// ---- rows, columns, bands and sorting ---------------------------------------------------------

TEST_CASE("The table menu hides, converts and sorts the selected rows and columns", "[ui][window][table]")
{
    Window w;
    const EntityId table = w.starterId();
    w.put(table, 1, 1, "30");
    w.put(table, 2, 1, "10");
    w.put(table, 3, 1, "20");

    SelectionState column;
    column.activeTable = table;
    column.cells = CellRange{1, 1, 3, 1};
    column.currentRow = 1;
    column.currentCol = 1;
    w.window->canvas().setSelection(column);
    w.trigger("sortAscending");
    CHECK(w.textAt(table, 1, 1) == "10");
    CHECK(w.textAt(table, 2, 1) == "20");
    CHECK(w.textAt(table, 3, 1) == "30");
    w.trigger("sortDescending");
    CHECK(w.textAt(table, 1, 1) == "30");
    w.trigger("undo"); // the sort is one step: rules and row order

    SelectionState row;
    row.activeTable = table;
    row.cells = CellRange{1, 0, 1, 2};
    row.currentRow = 1;
    row.currentCol = 0;
    w.window->canvas().setSelection(row);
    w.trigger("hideRows");
    CHECK(w.session.model().tableById(table)->isRowHidden(1));
    // The hidden row leaves the selection; showing again needs no selection of it.
    w.trigger("showRows");
    CHECK_FALSE(w.session.model().tableById(table)->isRowHidden(1));
    CHECK_FALSE(w.window->action("showRows")->isEnabled());

    w.trigger("insertRowsBelow");
    CHECK(w.session.model().tableById(table)->rowCount() == 7);
    w.trigger("deleteRows");
    CHECK(w.session.model().tableById(table)->rowCount() == 6);
}

// ---- the tabs of the rows and columns ----------------------------------------------------------

TEST_CASE("The row and column tabs follow the pointer", "[ui][window][tabs]")
{
    Window w;
    w.buildDemo();
    const EntityId table = w.starterId();
    ousia::ui::TableGraphicsItem* item = w.scene()->tableItem(table);
    REQUIRE(item != nullptr);
    // The second table of the demo: the one with the cell controls.
    EntityId other = kInvalidId;
    for (const Table* candidate : w.objects<Table>()) {
        if (candidate->id() != table) {
            other = candidate->id();
        }
    }
    REQUIRE(other != kInvalidId);
    ousia::ui::TableGraphicsItem* otherItem = w.scene()->tableItem(other);
    REQUIRE(otherItem != nullptr);

    // The pointer moves with no button held. QTest::mouseMove only moves the
    // cursor then, which the offscreen platform does not report back: the move
    // event is sent the way the window system would.
    const auto hover = [&](const QPoint& point) {
        QMouseEvent move(QEvent::MouseMove, QPointF(point), w.view->viewport()->mapToGlobal(point), Qt::NoButton,
            Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(w.view->viewport(), &move);
        w.process();
    };
    const QPoint emptyCanvas(12, 12);
    // The demo scrolled the canvas while it was built: back to the origin,
    // so that the screenshots show the first table whole.
    const auto home = [&] {
        w.view->horizontalScrollBar()->setValue(w.view->horizontalScrollBar()->minimum());
        w.view->verticalScrollBar()->setValue(w.view->verticalScrollBar()->minimum());
        w.process();
    };
    home();

    // No pointer over a table: neither shows its tabs.
    hover(emptyCanvas);
    CHECK_FALSE(item->showsTabs());
    CHECK_FALSE(otherItem->showsTabs());
    w.shot("tabs-idle");

    // Over a cell: the tabs of that table show, detached from it.
    hover(w.cellPoint(table, 2, 1));
    CHECK(item->isHovered());
    CHECK(item->showsTabs());
    CHECK_FALSE(otherItem->showsTabs());
    CHECK(item->boundingRect().contains(item->columnStripRect(0)));
    CHECK(item->boundingRect().contains(item->rowStripRect(1)));
    w.shot("tabs-hover");

    // The name and the gap around the table belong to it.
    hover(w.chromePoint(table, QPointF(60.0, -44.0)));
    CHECK(item->showsTabs());
    hover(w.chromePoint(table, QPointF(3.0, 3.0)));
    CHECK(item->showsTabs());

    // Another table: the tabs go with the pointer.
    hover(w.cellPoint(other, 1, 1));
    CHECK_FALSE(item->showsTabs());
    CHECK(otherItem->showsTabs());
    w.shot("tabs-hover-other");

    // The empty canvas: no tabs anywhere.
    hover(emptyCanvas);
    CHECK_FALSE(item->showsTabs());
    CHECK_FALSE(otherItem->showsTabs());

    // A click selects a cell and makes the table active; its tabs stay as
    // long as the pointer does, then go — the selection stays.
    hover(w.cellPoint(table, 2, 1));
    w.clickCell(table, 2, 1);
    CHECK(item->isActive());
    CHECK(item->showsTabs());
    w.shot("tabs-active");
    const auto selection = w.window->canvas().selection();
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(w.view->viewport(), &leave);
    w.process();
    CHECK(item->isActive());
    CHECK_FALSE(item->showsTabs());
    CHECK(w.window->canvas().selection().cells == selection.cells);
    w.shot("tabs-active-left");

    // Back over the table: they come again, whether it is active or not.
    hover(w.cellPoint(table, 3, 2));
    CHECK(item->showsTabs());
    // A click on the empty canvas leaves no table active.
    QTest::mouseClick(w.view->viewport(), Qt::LeftButton, Qt::NoModifier, emptyCanvas);
    w.process();
    CHECK_FALSE(item->isActive());
    hover(w.cellPoint(table, 1, 0));
    CHECK_FALSE(item->isActive());
    CHECK(item->showsTabs());
    w.shot("tabs-inactive-hover");

    // The scene moves under a pointer that stays where it is: the tabs follow
    // what comes under the pointer. Zooming out, anchored at the centre of
    // the viewport, moves the first table away from where the pointer is.
    const QPoint pointer = w.cellPoint(table, 1, 0);
    const auto zoom = [&](int percent) {
        qobject_cast<ousia::ui::CanvasView*>(w.view)->setZoomPercent(percent);
        w.process();
    };
    const auto pointerOverFrame = [&] {
        return item->mapRectToScene(item->frameRect()).contains(w.view->mapToScene(pointer));
    };
    zoom(50);
    CHECK_FALSE(pointerOverFrame());
    CHECK_FALSE(item->showsTabs());
    zoom(100);
    // Wherever the table came to lie, the tabs say whether the pointer is on it.
    CHECK(item->showsTabs() == pointerOverFrame());

    // A pointer that left the canvas hovers nothing, however the scene moves.
    hover(w.cellPoint(table, 1, 0));
    CHECK(item->showsTabs());
    QApplication::sendEvent(w.view->viewport(), &leave);
    w.process();
    zoom(50);
    zoom(100);
    CHECK_FALSE(item->showsTabs());
    // Back on the canvas, they come again.
    hover(w.cellPoint(table, 1, 0));
    CHECK(item->showsTabs());
}

// ---- tool pages, the inspector, files -----------------------------------------------------------

TEST_CASE("Tool pages, the inspector and the window title follow the actions", "[ui][window][pages]")
{
    Window w;
    REQUIRE(w.window->isInspectorShown());
    w.trigger("scriptLibrary");
    CHECK(w.window->canvas().currentTool() == 0);
    CHECK_FALSE(w.window->action("insertTable")->isEnabled());
    w.trigger("sqlWorkbench");
    CHECK(w.window->canvas().currentTool() == 1);
    w.trigger("sqlWorkbench");
    CHECK(w.window->canvas().currentSheet() == w.sheetId); // asking for the page shown brings the sheet back
    w.trigger("toggleInspector");
    CHECK_FALSE(w.window->isInspectorShown());
    w.trigger("toggleInspector");
    CHECK(w.window->isInspectorShown());

    w.trigger("find");
    QDialog* find = nullptr;
    for (QDialog* dialog : w.window->findChildren<QDialog*>()) {
        if (dialog->isVisible()) {
            find = dialog;
        }
    }
    REQUIRE(find != nullptr);
    QLineEdit* search = find->findChild<QLineEdit*>();
    REQUIRE(search != nullptr);
    search->setText("文本");
    w.process();
    find->close();

    // The title names the document and says whether it is stored.
    CHECK(w.window->windowTitle().toStdString().find("OusiaSheets") != std::string::npos);
    w.put(w.starterId(), 1, 1, "1");
    CHECK(w.window->windowTitle().toStdString().find("未存储") != std::string::npos);
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "ousia-window-test.ousia";
    std::error_code ignored;
    std::filesystem::remove(file, ignored);
    REQUIRE(w.window->saveToFile(file.string()));
    CHECK(w.window->windowTitle().toStdString().find("已存储") != std::string::npos);
    CHECK(std::filesystem::exists(file));
    CHECK_FALSE(w.window->action("deleteSheet")->isEnabled()); // the only sheet stays
    w.trigger("newSheet");
    CHECK(w.window->action("deleteSheet")->isEnabled());
    std::filesystem::remove(file, ignored);
}

TEST_CASE("Files go in and out through the window", "[ui][window][files]")
{
    Window w;
    w.put(w.starterId(), 1, 1, "12");
    w.put(w.starterId(), 2, 1, "7");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "ousia-window-files";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::string error;
    REQUIRE(w.window->exportCsv(w.starterId(), (dir / "table.csv").string(), &error));
    REQUIRE(w.window->exportJson(w.starterId(), (dir / "table.json").string(), &error));
    REQUIRE(w.window->exportPdf((dir / "sheet.pdf").string(), &error));
    REQUIRE(w.window->exportPng((dir / "sheet.png").string(), &error));
    REQUIRE(w.window->exportSvg((dir / "sheet.svg").string(), &error));
    REQUIRE(w.window->exportDocumentJson((dir / "document.json").string(), &error));
    for (const char* name : {"table.csv", "table.json", "sheet.pdf", "sheet.png", "sheet.svg", "document.json"}) {
        CHECK(std::filesystem::file_size(dir / name) > 0);
    }
    const std::size_t tables = w.objects<Table>().size();
    REQUIRE(w.window->importFromFile((dir / "table.csv").string(), &error));
    CHECK(w.objects<Table>().size() == tables + 1);
    std::filesystem::remove_all(dir);
}

// ---- the pictures -------------------------------------------------------------------------------

TEST_CASE("The window shows the document of the mockups", "[ui][window][pictures]")
{
    Window w;
    w.buildDemo();
    REQUIRE(w.summaryId != kInvalidId);
    CHECK(w.textAt(w.summaryId, 5, 1) == "48200");
    CHECK(w.textAt(w.summaryId, 5, 2) == "31400");
    // The balance column is computed, row by row; its footer cell is a value.
    CHECK(w.textAt(w.summaryId, 1, 3) == "3300");
    CHECK(w.textAt(w.summaryId, 4, 3) == "5100");
    CHECK(w.textAt(w.summaryId, 5, 3) == "16800");
    REQUIRE(w.objects<Chart>().size() == 1);
    // The schema the workbench queries follows the document without being asked to.
    std::vector<std::string> queryable;
    for (const auto& info : w.session.sql().tables()) {
        queryable.push_back(info.qualifiedName);
    }
    CHECK(std::find(queryable.begin(), queryable.end(), "概览::月度汇总") != queryable.end());
    CHECK(std::find(queryable.begin(), queryable.end(), "概览::任务与指标") != queryable.end());

    // A selection with figures, the chart and the second table: the main view.
    SelectionState selection;
    selection.activeTable = w.summaryId;
    selection.cells = CellRange{1, 1, 4, 1};
    selection.currentRow = 1;
    selection.currentCol = 1;
    w.window->canvas().setSelection(selection);
    w.process();
    w.shot("01-main");
    w.trigger("zoomFit");
    w.shot("01b-fit");

    // The column formula editor, opened on a data row of the balance column.
    w.clickCell(w.summaryId, 1, 3, Qt::NoModifier);
    w.key(Qt::Key_F2);
    {
        const auto* editor = w.window->findChild<ousia::ui::FormulaPopupEditor*>("formulaEditor");
        REQUIRE(editor != nullptr);
        CHECK(editor->isEditing());
        CHECK(editor->source() == QString::fromUtf8("收入 - 支出"));
    }
    w.shot("02-formula-editor");
    w.key(Qt::Key_Escape);

    // The inspector's pages.
    QTabWidget* tabs = w.window->findChild<QTabWidget*>("mainTabs");
    REQUIRE(tabs != nullptr);
    REQUIRE(tabs->count() == 3);
    tabs->setCurrentIndex(1);
    w.shot("03-inspector-organize");
    tabs->setCurrentIndex(2);
    w.shot("04-inspector-document");

    // Nothing selected: the format tab waits for a selection.
    QTest::mouseClick(w.view->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(w.view->viewport()->width() - 30, w.view->viewport()->height() - 30));
    w.process();
    tabs->setCurrentIndex(0);
    w.shot("04b-format-without-selection");
    w.trigger("scriptLibrary");
    w.shot("05-script-library");
    w.trigger("sqlWorkbench");
    w.shot("06-sql-workbench");
    w.trigger("sqlWorkbench");
    // A chart selected: its page of the inspector.
    w.window->canvas().focusObject(w.objects<Chart>().front()->id());
    w.process();
    tabs->setCurrentIndex(0);
    w.shot("07-inspector-chart");
    w.trigger("duplicateSheet");
    w.shot("08-sheet-copy");
}
