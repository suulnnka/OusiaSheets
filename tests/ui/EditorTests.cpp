#include <catch2/catch_all.hpp>

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "ui/Theme.h"
#include "ui/canvas/FormulaPopupEditor.h"
#include "ui/canvas/SummaryBar.h"

#include <QApplication>
#include <QClipboard>
#include <QLabel>
#include <QListWidget>
#include <QRectF>
#include <QSignalSpy>
#include <QSlider>
#include <QTest>
#include <QTextEdit>
#include <QToolButton>

#include <string>
#include <vector>

// So that QSignalSpy can read the highlights a signal carries.
Q_DECLARE_METATYPE(std::vector<ousia::ui::ReferenceHighlight>)

using namespace ousia;
using ousia::core::CellKey;
using ousia::core::CellValue;
using ousia::core::ColumnKey;
using ousia::core::EntityId;

namespace {

// The one application of the process; the offscreen platform is set by CTest.
QApplication& application()
{
    static int argc = 1;
    static char name[] = "test";
    static char* argv[] = {name, nullptr};
    static QApplication app(argc, argv);
    static const bool registered = [] {
        qRegisterMetaType<std::vector<ousia::ui::ReferenceHighlight>>();
        return true;
    }();
    (void)registered;
    return app;
}

// A document with values in the first column of the starter table; the
// first row of that table is its header row.
struct Fixture {
    app::DocumentSession session;
    EntityId tableId = core::kInvalidId;

    Fixture()
    {
        application();
        const core::Table* table = session.model().tableById(session.model().grids().front()->id());
        REQUIRE(table != nullptr);
        tableId = table->id();
        put(0, 0, CellValue::number(2));
        put(1, 0, CellValue::number(3));
        put(2, 0, CellValue::text("text"));
    }

    CellKey key(int row, int col)
    {
        const core::Table* table = session.model().tableById(tableId);
        return CellKey{tableId, table->rowIdAt(row), table->colIdAt(col)};
    }

    void put(int row, int col, CellValue value)
    {
        REQUIRE(session.execute(std::make_unique<app::EditCellsCommand>(
            std::vector<std::pair<CellKey, CellValue>>{{key(row, col), std::move(value)}})));
    }

    ColumnKey column(int col)
    {
        const core::Table* table = session.model().tableById(tableId);
        return ColumnKey{tableId, table->colIdAt(col)};
    }
};

// A viewport with the formula editor of a fixture on it.
struct EditorHarness {
    explicit EditorHarness(Fixture& fixture)
        : fixture(fixture)
        , editor(fixture.session, &viewport)
    {
        viewport.setObjectName("viewport");
        viewport.resize(900, 700);
        viewport.show();
        application().processEvents();
    }

    // Opens the editor on column *col*, with the preview computed for the
    // data row *previewRow*.
    void open(int col, const std::string& initial, const QRectF& anchor = QRectF(120, 100, 140, 30), int previewRow = 1)
    {
        editor.open(fixture.column(col), previewRow, anchor, QString::fromStdString(initial));
        application().processEvents();
    }

    QTextEdit* code() const { return editor.findChild<QTextEdit*>("formulaCode"); }
    QLabel* status() const { return editor.findChild<QLabel*>("formulaStatus"); }
    QListWidget* completion() const { return editor.findChild<QListWidget*>("formulaCompletion"); }

    Fixture& fixture;
    QWidget viewport;
    ui::FormulaPopupEditor editor;
};

// Lets the debounce of the preview fire.
void settle()
{
    QTest::qWait(320);
    application().processEvents();
}

std::vector<ui::ReferenceHighlight> lastHighlights(const QSignalSpy& spy)
{
    REQUIRE(spy.count() > 0);
    return spy.last().at(0).value<std::vector<ui::ReferenceHighlight>>();
}

} // namespace

TEST_CASE("The formula editor opens under the column and previews what is typed", "[ui][formula-editor]")
{
    Fixture fixture;
    EditorHarness harness(fixture);
    REQUIRE(harness.code() != nullptr);
    REQUIRE(harness.status() != nullptr);

    SECTION("below the anchor, or above it when there is no room")
    {
        harness.open(2, "A0 + A1", QRectF(120, 100, 140, 30));
        CHECK(harness.editor.isVisible());
        CHECK(harness.editor.isEditing());
        CHECK(harness.editor.y() >= 130);
        CHECK(harness.editor.source() == "A0 + A1");
        CHECK(harness.editor.column() == fixture.column(2));

        // The header names the column by its table, its letter and its title.
        QLabel* title = harness.editor.findChild<QLabel*>("formulaTitle");
        REQUIRE(title != nullptr);
        const core::Table* table = fixture.session.model().tableById(fixture.tableId);
        std::string expected = table->name() + " · 列 C";
        if (!table->columnTitle(2).empty()) {
            expected += "（" + table->columnTitle(2) + "）";
        }
        CHECK(title->text().toStdString() == expected);

        harness.open(2, "A0", QRectF(120, 680, 140, 20));
        CHECK(harness.editor.y() + harness.editor.height() <= 700);

        harness.editor.close();
        CHECK_FALSE(harness.editor.isEditing());
    }

    SECTION("the preview follows the text")
    {
        harness.open(2, "A0 + A1");
        // Computed at once when the editor opens, for the first data row.
        CHECK(harness.editor.where().rowPos == 1);
        CHECK(harness.status()->text() == QString::fromUtf8("第 1 行预览: 结果 = 5"));

        harness.editor.insertText(" * 2");
        CHECK(harness.editor.source() == "A0 + A1 * 2");
        settle();
        CHECK(harness.status()->text() == QString::fromUtf8("第 1 行预览: 结果 = 8"));

        // The "=" that opened the editor is not part of the formula.
        harness.editor.close();
        harness.open(2, "");
        harness.editor.insertText("=");
        harness.editor.insertText("A0");
        CHECK(harness.editor.source() == "A0");

        // A broken formula shows why.
        harness.code()->setPlainText("A0 +");
        settle();
        CHECK(harness.status()->text().startsWith(QString::fromUtf8("错误")));
        harness.code()->setPlainText("SUM(A0:A1) + SUM(1, 2)");
        settle();
        CHECK(harness.status()->text() == QString::fromUtf8("第 1 行预览: 结果 = 8"));

        // Nothing typed: a hint. Nothing was written to the column all along.
        harness.code()->setPlainText("");
        settle();
        CHECK(harness.status()->text().startsWith(QString::fromUtf8("输入列公式")));
        const core::Table* table = fixture.session.model().tableById(fixture.tableId);
        CHECK_FALSE(table->cols[2].isFormula());
        CHECK(table->valueAt(1, 2).isEmpty());
    }

    SECTION("the preview is computed for one data row, as the formula reads that row")
    {
        // The rows hold 2 / 3 / "text" / 10 / 20.
        fixture.put(3, 0, CellValue::number(10));
        fixture.put(4, 0, CellValue::number(20));

        // A bare column is the column's value in the row being computed.
        harness.open(2, "A * 2", QRectF(120, 100, 140, 30), 3);
        CHECK(harness.editor.where().rowPos == 3);
        CHECK(harness.status()->text() == QString::fromUtf8("第 3 行预览: 结果 = 20"));
        harness.editor.setPreviewRow(1);
        CHECK(harness.status()->text() == QString::fromUtf8("第 1 行预览: 结果 = 6"));
        // The header row is no data row: the preview stays where it was.
        harness.editor.setPreviewRow(0);
        CHECK(harness.editor.where().rowPos == 1);
        harness.editor.setPreviewRow(2);
        CHECK(harness.status()->text().startsWith(QString::fromUtf8("错误"))); // "text" * 2

        // What a row offset reads for that row is shown before the result.
        harness.open(2, "A$1 + A", QRectF(120, 100, 140, 30), 4);
        CHECK(harness.status()->text() == QString::fromUtf8("第 4 行预览: A$1 = 10 -> 结果 = 30"));
    }
}

TEST_CASE("The formula editor reports its references for the canvas to outline", "[ui][formula-editor]")
{
    Fixture fixture;
    EditorHarness harness(fixture);
    QSignalSpy spy(&harness.editor, &ui::FormulaPopupEditor::referencesChanged);

    harness.open(2, "A0:A2 + ");
    std::vector<ui::ReferenceHighlight> highlights = lastHighlights(spy);
    REQUIRE(highlights.size() == 1);
    CHECK(highlights[0].tableId == fixture.tableId);
    CHECK(highlights[0].range == ui::CellRange{0, 0, 2, 0});
    CHECK(highlights[0].slot == 0);
    CHECK(highlights[0].color == ui::theme().referenceColors[0]);

    // A reference picked on the canvas goes in at the caret and becomes the
    // one the next pick replaces.
    const int inserted = harness.editor.insertReference("B1:B3");
    CHECK(inserted == 1);
    CHECK(harness.editor.source() == "A0:A2 + B1:B3");
    highlights = lastHighlights(spy);
    REQUIRE(highlights.size() == 2);
    CHECK(highlights[1].range == ui::CellRange{1, 1, 3, 1});
    CHECK(highlights[1].color == ui::theme().referenceColors[1]);
    CHECK(highlights[1].active);
    REQUIRE(harness.editor.activeReference().has_value());
    CHECK(*harness.editor.activeReference() == 1);

    // The second pick replaces the first one.
    harness.editor.insertReference("B4");
    CHECK(harness.editor.source() == "A0:A2 + B4");
    highlights = lastHighlights(spy);
    REQUIRE(highlights.size() == 2);
    CHECK(highlights[1].range == ui::CellRange{4, 1, 4, 1});

    // A reference to a table that does not exist is left out.
    harness.code()->setPlainText("不存在的表::A0 + A1");
    application().processEvents();
    highlights = lastHighlights(spy);
    REQUIRE(highlights.size() == 1);
    CHECK(highlights[0].range == ui::CellRange{1, 0, 1, 0});
}

TEST_CASE("The formula editor commits, cancels and asks to clear", "[ui][formula-editor]")
{
    Fixture fixture;
    EditorHarness harness(fixture);
    QSignalSpy committed(&harness.editor, &ui::FormulaPopupEditor::committed);
    QSignalSpy cancelled(&harness.editor, &ui::FormulaPopupEditor::cancelled);
    QSignalSpy cleared(&harness.editor, &ui::FormulaPopupEditor::cleared);

    harness.open(2, "A0 * 3");
    QTest::keyClick(harness.code()->viewport(), Qt::Key_Return);
    REQUIRE(committed.count() == 1);
    CHECK(committed.last().at(0).toString() == "A0 * 3");
    CHECK_FALSE(harness.editor.isEditing());

    harness.open(2, "A0");
    QTest::keyClick(harness.code()->viewport(), Qt::Key_Escape);
    CHECK(cancelled.count() == 1);
    CHECK(committed.count() == 1);
    CHECK_FALSE(harness.editor.isEditing());

    harness.open(2, "A0");
    QToolButton* accept = harness.editor.findChild<QToolButton*>("formulaAccept");
    REQUIRE(accept != nullptr);
    QTest::mouseClick(accept, Qt::LeftButton);
    CHECK(committed.count() == 2);
    CHECK(committed.last().at(0).toString() == "A0");

    // "清除公式" is offered for a column that has a formula only; it emits
    // nothing itself, the canvas turns the column back into a data column.
    QToolButton* clear = harness.editor.findChild<QToolButton*>("formulaClear");
    REQUIRE(clear != nullptr);
    harness.open(2, "A0");
    CHECK_FALSE(clear->isEnabled());
    QTest::mouseClick(clear, Qt::LeftButton);
    CHECK(cleared.count() == 0);
    REQUIRE(fixture.session.execute(std::make_unique<app::SetColumnFormulaCommand>(fixture.column(2), "A0")));
    harness.open(2, "A0");
    CHECK(clear->isEnabled());
    QTest::mouseClick(clear, Qt::LeftButton);
    REQUIRE(cleared.count() == 1);
    CHECK(committed.count() == 2);
    CHECK_FALSE(harness.editor.isEditing());
    // The column still has its formula: clearing it is the controller's job.
    CHECK(fixture.session.model().tableById(fixture.tableId)->cols[2].isFormula());

    // Shift+Enter makes a new line inside a long formula instead.
    harness.open(2, "A0 +");
    QTest::keyClick(harness.code()->viewport(), Qt::Key_Return, Qt::ShiftModifier);
    CHECK(harness.editor.isEditing());
    CHECK(committed.count() == 2);
    CHECK(harness.editor.source().contains('\n'));

    // Losing the focus to the canvas, to pick a column or a cell, commits nothing.
    harness.viewport.setFocus();
    application().processEvents();
    CHECK(committed.count() == 2);
    CHECK(harness.editor.isEditing());
}

TEST_CASE("The formula editor completes function names and methods", "[ui][formula-editor]")
{
    Fixture fixture;
    EditorHarness harness(fixture);
    REQUIRE(harness.completion() != nullptr);

    harness.open(2, "");
    QTest::keyClicks(harness.code()->viewport(), "SU");
    application().processEvents();
    CHECK(harness.completion()->isVisible());
    REQUIRE(harness.completion()->count() >= 1);
    CHECK(harness.completion()->item(0)->text().startsWith("SUM "));
    QTest::keyClick(harness.code()->viewport(), Qt::Key_Return);
    CHECK(harness.editor.source() == "SUM(");
    CHECK_FALSE(harness.completion()->isVisible());

    // After a dot: the methods of ranges and arrays.
    harness.open(2, "");
    QTest::keyClicks(harness.code()->viewport(), "A0:A2.su");
    application().processEvents();
    CHECK(harness.completion()->isVisible());
    REQUIRE(harness.completion()->count() == 1);
    CHECK(harness.completion()->item(0)->text().startsWith("sum "));
    QTest::keyClick(harness.code()->viewport(), Qt::Key_Tab);
    CHECK(harness.editor.source() == "A0:A2.sum(");
    QTest::keyClicks(harness.code()->viewport(), ")");
    settle();
    INFO(harness.status()->text().toStdString());
    CHECK(harness.status()->text() == QString::fromUtf8("第 1 行预览: 结果 = 5"));

    // Nothing is offered inside a string.
    harness.open(2, "\"");
    QTest::keyClicks(harness.code()->viewport(), "SU");
    application().processEvents();
    CHECK_FALSE(harness.completion()->isVisible());

    // Escape closes the list and leaves the formula alone.
    harness.open(2, "");
    QTest::keyClicks(harness.code()->viewport(), "AV");
    application().processEvents();
    CHECK(harness.completion()->isVisible());
    QTest::keyClick(harness.code()->viewport(), Qt::Key_Escape);
    CHECK_FALSE(harness.completion()->isVisible());
    CHECK(harness.editor.isEditing());
    CHECK(harness.editor.source() == "AV");
}

TEST_CASE("Clicking a pill makes its reference the one a canvas pick replaces", "[ui][formula-editor]")
{
    Fixture fixture;
    EditorHarness harness(fixture);
    QSignalSpy activated(&harness.editor, &ui::FormulaPopupEditor::referenceActivated);

    harness.open(2, "A0:A2 + B1");
    QTextEdit* code = harness.code();
    QTextCursor cursor = code->textCursor();
    cursor.setPosition(2); // inside the first reference
    const QPoint onFirstPill = code->cursorRect(cursor).center();
    QTest::mouseClick(code->viewport(), Qt::LeftButton, Qt::NoModifier, onFirstPill);
    application().processEvents();
    REQUIRE(activated.count() == 1);
    CHECK(activated.last().at(0).toInt() == 0);
    REQUIRE(harness.editor.activeReference().has_value());
    CHECK(*harness.editor.activeReference() == 0);

    harness.editor.insertReference("B1:B3");
    CHECK(harness.editor.source() == "B1:B3 + B1");
}

TEST_CASE("The summary bar adds up the selected cells", "[ui][summary-bar]")
{
    Fixture fixture;
    using ousia::ui::CellRange;
    using ousia::ui::SelectionState;
    using ousia::ui::SummaryBar;

    const core::DocumentModel& model = fixture.session.model();
    fixture.put(3, 0, CellValue::number(5));
    fixture.put(4, 0, CellValue::boolean(true));
    fixture.put(5, 0, CellValue::error(core::ErrorCode::DivByZero, "x"));
    fixture.put(0, 1, CellValue::number(30));

    SECTION("the figures")
    {
        const SummaryBar::Summary summary = SummaryBar::summarize(model, fixture.tableId, CellRange{0, 0, 4, 0});
        // The text and the boolean count; only the numbers are added up.
        CHECK(summary.count == 5);
        CHECK(summary.numbers == 3);
        CHECK(summary.sum == 10.0);
        CHECK(summary.average == Catch::Approx(10.0 / 3.0));
        CHECK(summary.minimum == 2.0);
        CHECK(summary.maximum == 5.0);
        CHECK(summary.hasNumbers);
        CHECK(summary.errorLabel.empty());

        // An error is among the cells: its label stands for the figures.
        const SummaryBar::Summary withError = SummaryBar::summarize(model, fixture.tableId, CellRange{0, 0, 5, 0});
        CHECK(withError.count == 6);
        CHECK(withError.errorLabel == "#DIV/0!");
    }

    SECTION("how a selection is written")
    {
        CHECK(SummaryBar::rangeText(CellRange{1, 1, 1, 1}, 6, 3) == "B1");
        CHECK(SummaryBar::rangeText(CellRange{1, 1, 3, 2}, 6, 3) == "B1:C3");
        CHECK(SummaryBar::rangeText(CellRange{0, 1, 5, 1}, 6, 3) == "B");
        CHECK(SummaryBar::rangeText(CellRange{0, 1, 5, 2}, 6, 3) == "B:C");
        CHECK(SummaryBar::rangeText(CellRange{1, 0, 3, 2}, 6, 3) == "1:3");
        CHECK(SummaryBar::rangeText(CellRange{0, 0, 5, 2}, 6, 3) == QString::fromUtf8("全部单元格"));
    }

    SECTION("the bar")
    {
        SummaryBar bar(fixture.session);
        bar.show();
        application().processEvents();
        QSignalSpy copied(&bar, &SummaryBar::valueCopied);
        QSignalSpy zoom(&bar, &SummaryBar::zoomChangeRequested);
        QLabel* selection = bar.findChild<QLabel*>("selectionLabel");
        QToolButton* sum = bar.findChild<QToolButton*>("sumFigure");
        QToolButton* count = bar.findChild<QToolButton*>("countFigure");
        QToolButton* average = bar.findChild<QToolButton*>("averageFigure");
        QToolButton* zoomLabel = bar.findChild<QToolButton*>("zoomLabel");
        QSlider* slider = bar.findChild<QSlider*>("zoomSlider");
        REQUIRE(selection != nullptr);
        REQUIRE(sum != nullptr);
        REQUIRE(count != nullptr);
        REQUIRE(average != nullptr);
        REQUIRE(zoomLabel != nullptr);
        REQUIRE(slider != nullptr);

        // Nothing selected.
        SelectionState state;
        bar.setSelection(state);
        CHECK(selection->text().isEmpty());
        CHECK_FALSE(sum->isVisibleTo(&bar));

        // One cell: where it is, no figures.
        state.activeTable = fixture.tableId;
        state.cells = CellRange{1, 0, 1, 0};
        state.currentRow = 1;
        state.currentCol = 0;
        bar.setSelection(state);
        CHECK(bar.selectionText() == QString::fromUtf8("选区: ") + "A1");
        CHECK_FALSE(sum->isVisibleTo(&bar));

        // A range: the figures, and a click copies one.
        state.cells = CellRange{0, 0, 3, 0};
        bar.setSelection(state);
        CHECK(bar.selectionText() == QString::fromUtf8("选区: ") + "A0:A3");
        CHECK(count->isVisibleTo(&bar));
        CHECK(count->text() == QString::fromUtf8("计数: 4"));
        CHECK(sum->text() == QString::fromUtf8("求和: 10"));
        CHECK(average->text() == QString::fromUtf8("平均: 3.3333333333333335"));
        QTest::mouseClick(sum, Qt::LeftButton);
        REQUIRE(copied.count() == 1);
        CHECK(copied.last().at(0).toString() == "10");
        CHECK(QApplication::clipboard()->text() == "10");

        // An object instead of cells.
        state.cells.reset();
        state.objects.push_back(fixture.tableId);
        bar.setSelection(state);
        CHECK(selection->text() == QString::fromUtf8("已选中“表格”"));

        // Zoom: showing a zoom is not asking for one.
        bar.setZoomPercent(150);
        CHECK(zoomLabel->text() == "150%");
        CHECK(zoom.count() == 0);
        QTest::mouseClick(zoomLabel, Qt::LeftButton);
        REQUIRE(zoom.count() == 1);
        CHECK(zoom.last().at(0).toInt() == 100);
        const int at100 = slider->value();
        slider->setValue(at100 + 2);
        REQUIRE(zoom.count() == 2);
        CHECK(zoom.last().at(0).toInt() > 100);

        // The figures follow a change of the selected table.
        state.objects.clear();
        state.cells = CellRange{0, 0, 0, 1};
        bar.setSelection(state);
        CHECK(sum->text() == QString::fromUtf8("求和: 32"));
        fixture.put(0, 0, CellValue::number(7));
        CHECK(sum->text() == QString::fromUtf8("求和: 32")); // not told yet
        core::DocumentChangeEvent event = core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::CellsChanged, fixture.tableId);
        bar.documentChanged(std::vector<core::DocumentChangeEvent>{event});
        CHECK(sum->text() == QString::fromUtf8("求和: 37"));
        // A message takes the space in between; the figures stay.
        bar.showMessage("已拷贝 10", 1500);
        CHECK(sum->isVisibleTo(&bar));
    }
}
