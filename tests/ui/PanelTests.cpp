// Widget tests for the inspector sidebar and the two tool pages (script
// library, SQL workbench). The widgets are driven through their documented
// object names, exactly the way the main window's checks find them.

#include <catch2/catch_all.hpp>

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>
#include <QToolButton>

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "core/model/Document.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "ui/Selection.h"
#include "ui/inspector/InspectorView.h"
#include "ui/panels/ScriptLibraryView.h"
#include "ui/panels/SqlWorkbenchView.h"

#include <memory>
#include <string>
#include <vector>

namespace {

// One QApplication per test process, created before the first widget.
QApplication& testApp()
{
    static int argc = 1;
    static char name[] = "panel-tests";
    static char* argv[] = {name, nullptr};
    static QApplication app(argc, argv);
    return app;
}

// One session with the untitled starter document (sheet 概览, table 表格,
// 6 rows x 3 columns) and the three panels, all shown.
struct Panels {
    std::unique_ptr<ousia::app::DocumentSession> session;
    std::unique_ptr<ousia::ui::InspectorView> inspector;
    std::unique_ptr<ousia::ui::ScriptLibraryView> library;
    std::unique_ptr<ousia::ui::SqlWorkbenchView> workbench;

    Panels()
    {
        testApp();
        session = std::make_unique<ousia::app::DocumentSession>();
        inspector = std::make_unique<ousia::ui::InspectorView>(*session);
        library = std::make_unique<ousia::ui::ScriptLibraryView>(*session);
        workbench = std::make_unique<ousia::ui::SqlWorkbenchView>(*session);
        inspector->resize(280, 700);
        inspector->show();
        library->resize(900, 700);
        library->show();
        workbench->resize(900, 700);
        workbench->show();
    }

    ousia::core::DocumentModel& model() const { return session->model(); }

    // The one table of the starter document.
    ousia::core::Table& table() const
    {
        for (const auto& sheet : model().sheets()) {
            for (const auto& object : sheet.objects) {
                if (auto* found = dynamic_cast<ousia::core::Table*>(object.get())) {
                    return *found;
                }
            }
        }
        throw std::runtime_error("the starter document has no table");
    }

    // A selection of one cell (row/col are visual positions).
    ousia::ui::SelectionState cellSelection(int row, int col) const
    {
        ousia::ui::SelectionState selection;
        selection.activeTable = table().id();
        selection.cells = ousia::ui::CellRange::cell(row, col);
        selection.anchorRow = row;
        selection.anchorCol = col;
        selection.currentRow = row;
        selection.currentCol = col;
        return selection;
    }

    void writeCell(int row, int col, const ousia::core::CellValue& value)
    {
        ousia::core::Table& grid = table();
        std::vector<std::pair<ousia::core::CellKey, ousia::core::CellValue>> cells;
        cells.emplace_back(ousia::core::CellKey{grid.id(), grid.rowIdAt(row), grid.colIdAt(col)}, value);
        REQUIRE(session->execute(std::make_unique<ousia::app::EditCellsCommand>(std::move(cells))));
    }

    static ousia::core::CellValue number(double value)
    {
        return ousia::core::CellValue::number(value);
    }

    static ousia::core::CellValue text(const char* value)
    {
        return ousia::core::CellValue::text(value);
    }

    // The text of one cell as the canvas shows it.
    std::string cellText(int row, int col) const
    {
        const ousia::core::Table& grid = table();
        return grid.valueAt(row, col).toPlainString();
    }
};

// Clicks any kind of button found by object name.
void click(const QWidget& scope, const char* objectName)
{
    auto* button = scope.findChild<QAbstractButton*>(objectName);
    REQUIRE(button != nullptr);
    button->click();
}

void click(QWidget& scope, const char* objectName)
{
    click(const_cast<const QWidget&>(scope), objectName);
}

// Switches the inspector's format tab to the sub-tab with *title*.
void openSubTab(ousia::ui::InspectorView& inspector, const char* title)
{
    auto* button = inspector.findChild<QToolButton*>(title);
    REQUIRE(button != nullptr);
    button->click();
}

// The visible page of the inspector's format stack.
QWidget* visibleFormatPage(ousia::ui::InspectorView& inspector)
{
    auto* stack = inspector.findChild<QStackedWidget*>("formatStack");
    REQUIRE(stack != nullptr);
    return stack->currentWidget();
}

} // namespace

// ---------------------------------------------------------------------------------------------
// InspectorView
// ---------------------------------------------------------------------------------------------

TEST_CASE("Inspector shows the table page for cells and a hint without a selection", "[panels][inspector]")
{
    Panels p;
    auto& inspector = *p.inspector;

    // A cell selection: the format tab shows 表格 / 列 / 单元格 / 文本 / 排列
    // and the visible page is the table page.
    inspector.setSelection(p.cellSelection(1, 0));
    auto* stack = inspector.findChild<QStackedWidget*>("formatStack");
    REQUIRE(stack != nullptr);
    REQUIRE(stack->count() == 5);
    auto* tableName = inspector.findChild<QLineEdit*>("tableNameEdit");
    REQUIRE(tableName != nullptr);
    REQUIRE(visibleFormatPage(inspector)->isAncestorOf(tableName));
    REQUIRE(inspector.findChild<QComboBox*>("formatKindCombo") != nullptr);

    // No selection: the format tab says what to select; the document's own
    // settings have their tab, with a selection or without.
    inspector.setSelection(ousia::ui::SelectionState{});
    auto* hint = inspector.findChild<QLabel*>("formatHintLabel");
    REQUIRE(hint != nullptr);
    REQUIRE(visibleFormatPage(inspector)->isAncestorOf(hint));
    auto* docTitle = inspector.findChild<QLineEdit*>("docTitleEdit");
    REQUIRE(docTitle != nullptr);
    auto* tabs = inspector.findChild<QTabWidget*>("mainTabs");
    REQUIRE(tabs != nullptr);
    REQUIRE(tabs->count() == 3);
    REQUIRE(tabs->widget(2)->isAncestorOf(docTitle));
    tabs->setCurrentIndex(2);
    REQUIRE(docTitle->isVisible());
}

TEST_CASE("The 列 page of the inspector shows the formula of the selected column", "[panels][inspector]")
{
    Panels p;
    auto& inspector = *p.inspector;
    ousia::core::Table& grid = p.table();
    const ousia::core::ColumnKey column{grid.id(), grid.colIdAt(1)};

    inspector.setSelection(p.cellSelection(1, 1));
    openSubTab(inspector, "列");
    auto* label = inspector.findChild<QLabel*>("columnFormulaLabel");
    auto* text = inspector.findChild<QPlainTextEdit*>("columnFormulaText");
    auto* edit = inspector.findChild<QPushButton*>("columnFormulaEditButton");
    auto* clear = inspector.findChild<QPushButton*>("columnFormulaClearButton");
    REQUIRE(label != nullptr);
    REQUIRE(text != nullptr);
    REQUIRE(edit != nullptr);
    REQUIRE(clear != nullptr);
    REQUIRE(visibleFormatPage(inspector)->isAncestorOf(text));

    // A data column says so; there is nothing to clear.
    std::string expected = "列 B";
    if (!grid.columnTitle(1).empty()) {
        expected += "（" + grid.columnTitle(1) + "）";
    }
    CHECK(label->text().toStdString() == expected);
    CHECK(text->toPlainText() == QString::fromUtf8("（普通数据列，没有列公式）"));
    CHECK_FALSE(clear->isEnabled());

    // The column gets a formula: the page shows it as it reads, and offers to
    // take it away.
    REQUIRE(p.session->execute(std::make_unique<ousia::app::SetColumnFormulaCommand>(column, "A * 2")));
    CHECK(text->toPlainText() == QString::fromUtf8("=A * 2"));
    CHECK(clear->isEnabled());

    // "编辑列公式…" hands the column to the formula editor of the canvas.
    ousia::core::EntityId requestedTable = ousia::core::kInvalidId;
    int requestedColumn = -1;
    QObject::connect(&inspector, &ousia::ui::InspectorView::columnFormulaRequested, &inspector,
        [&](ousia::core::EntityId tableId, int col) {
            requestedTable = tableId;
            requestedColumn = col;
        });
    edit->click();
    CHECK(requestedTable == grid.id());
    CHECK(requestedColumn == 1);

    // "清除列公式" makes it a data column again, as one undo step.
    clear->click();
    CHECK_FALSE(grid.cols[1].isFormula());
    CHECK(text->toPlainText() == QString::fromUtf8("（普通数据列，没有列公式）"));
    REQUIRE(p.session->undo());
    CHECK(grid.cols[1].isFormula());
    CHECK(grid.valueAt(1, 1).number() == Catch::Approx(0.0)); // an empty A1, times two
}

TEST_CASE("Changing 表尾行 runs a command that undo restores; the header row is not a setting", "[panels][inspector]")
{
    Panels p;
    auto& inspector = *p.inspector;
    ousia::core::Table& grid = p.table();

    inspector.setSelection(p.cellSelection(1, 0));
    // Every table has exactly one header row, row 0, and no header column:
    // the table page has nothing to choose for either.
    CHECK(inspector.findChild<QSpinBox*>("headerRowsSpin") == nullptr);
    CHECK(inspector.findChild<QSpinBox*>("headerColsSpin") == nullptr);
    CHECK(inspector.findChild<QWidget*>("freezeHeaderColsSwitch") == nullptr);
    REQUIRE(grid.headerRows() == 1);
    CHECK(grid.isHeaderRow(grid.rowIdAt(0)));

    auto* spin = inspector.findChild<QSpinBox*>("footerRowsSpin");
    REQUIRE(spin != nullptr);
    REQUIRE(spin->value() == grid.options.footerRows);

    spin->setValue(2);
    REQUIRE(grid.options.footerRows == 2);
    REQUIRE(p.session->canUndo());
    REQUIRE(p.session->undo());
    REQUIRE(grid.options.footerRows == 0);
}

TEST_CASE("The document title edit changes the settings and is undoable", "[panels][inspector]")
{
    Panels p;
    auto& inspector = *p.inspector;
    inspector.setSelection(ousia::ui::SelectionState{});

    auto* edit = inspector.findChild<QLineEdit*>("docTitleEdit");
    REQUIRE(edit != nullptr);
    edit->setText("预算 2026");
    QTest::keyClick(edit, Qt::Key_Return);
    REQUIRE(p.model().settings().title == "预算 2026");
    REQUIRE(p.session->undo());
    REQUIRE(p.model().settings().title.empty());
}

TEST_CASE("A format change to 百分比 gives the selected cells a percent format", "[panels][inspector]")
{
    Panels p;
    auto& inspector = *p.inspector;
    ousia::core::Table& grid = p.table();

    inspector.setSelection(p.cellSelection(1, 1));
    auto* combo = inspector.findChild<QComboBox*>("formatKindCombo");
    REQUIRE(combo != nullptr);
    const int percent = combo->findText("百分比");
    REQUIRE(percent >= 0);
    combo->setCurrentIndex(percent);

    const ousia::core::Cell* cell = grid.cell(grid.rowIdAt(1), grid.colIdAt(1));
    REQUIRE(cell != nullptr);
    const ousia::core::CellFormat* format = p.model().formats().find(cell->formatId);
    REQUIRE(format != nullptr);
    REQUIRE(format->kind == ousia::core::FormatKind::Percent);

    // Undo restores the state before: the untouched cell is pruned again.
    REQUIRE(p.session->undo());
    const ousia::core::Cell* reverted = grid.cell(grid.rowIdAt(1), grid.colIdAt(1));
    if (reverted != nullptr) {
        REQUIRE(p.model().formats().find(reverted->formatId) == nullptr);
    }
}

TEST_CASE("The text panel's bold toggle sets bold in the selected cells' style", "[panels][inspector]")
{
    Panels p;
    auto& inspector = *p.inspector;
    ousia::core::Table& grid = p.table();

    inspector.setSelection(p.cellSelection(1, 0));
    openSubTab(inspector, "文本");
    click(inspector, "boldToggle");

    const ousia::core::Cell* cell = grid.cell(grid.rowIdAt(1), grid.colIdAt(0));
    REQUIRE(cell != nullptr);
    const ousia::core::CellStyle* style = p.model().styles().find(cell->styleId);
    REQUIRE(style != nullptr);
    REQUIRE(style->bold);

    // The toggle now shows the state of the current cell.
    openSubTab(inspector, "文本");
    auto* toggle = inspector.findChild<QToolButton*>("boldToggle");
    REQUIRE(toggle != nullptr);
    REQUIRE(toggle->isChecked());
}

TEST_CASE("整理: sorting reorders the body rows and undo restores them", "[panels][inspector]")
{
    Panels p;
    auto& inspector = *p.inspector;
    ousia::core::Table& grid = p.table();

    // Body values in a scrambled order (row 0 is the header band).
    p.writeCell(1, 0, Panels::number(30));
    p.writeCell(2, 0, Panels::number(10));
    p.writeCell(3, 0, Panels::number(20));
    p.writeCell(4, 0, Panels::number(50));
    p.writeCell(5, 0, Panels::number(40));

    inspector.setSelection(p.cellSelection(2, 0));
    auto* tabs = inspector.findChild<QTabWidget*>("mainTabs");
    REQUIRE(tabs != nullptr);
    tabs->setCurrentIndex(1); // 整理

    click(inspector, "sortAddButton");
    click(inspector, "sortApplyButton");

    std::vector<double> sorted;
    for (int row = 1; row <= 5; ++row) {
        sorted.push_back(grid.valueAt(row, 0).numeric().value_or(-1));
    }
    REQUIRE(sorted == std::vector<double>{10, 20, 30, 40, 50});

    // One undo takes the rows back (the sort rules stay, the order reverts).
    REQUIRE(p.session->undo());
    std::vector<double> restored;
    for (int row = 1; row <= 5; ++row) {
        restored.push_back(grid.valueAt(row, 0).numeric().value_or(-1));
    }
    REQUIRE(restored == std::vector<double>{30, 10, 20, 50, 40});
}

TEST_CASE("整理: a filter rule hides the matching-out rows", "[panels][inspector]")
{
    Panels p;
    auto& inspector = *p.inspector;
    ousia::core::Table& grid = p.table();

    p.writeCell(0, 0, Panels::text("数量"));
    p.writeCell(1, 0, Panels::number(10));
    p.writeCell(2, 0, Panels::number(20));
    p.writeCell(3, 0, Panels::number(30));

    inspector.setSelection(p.cellSelection(2, 0));
    auto* tabs = inspector.findChild<QTabWidget*>("mainTabs");
    REQUIRE(tabs != nullptr);
    tabs->setCurrentIndex(1);

    auto* value = inspector.findChild<QLineEdit*>("filterValueEdit");
    REQUIRE(value != nullptr);
    value->setText("20");
    click(inspector, "filterAddButton");
    click(inspector, "filterApplyButton");

    // Only the row 等于 20 stays visible; the others carry the flag.
    REQUIRE(grid.rows[static_cast<std::size_t>(1)].filteredOut);
    REQUIRE_FALSE(grid.rows[static_cast<std::size_t>(2)].filteredOut);
    REQUIRE(grid.rows[static_cast<std::size_t>(3)].filteredOut);

    // 清除筛选 shows everything again.
    click(inspector, "filterClearButton");
    for (int row = 1; row <= 3; ++row) {
        REQUIRE_FALSE(grid.rows[static_cast<std::size_t>(row)].filteredOut);
    }
}

// ---------------------------------------------------------------------------------------------
// ScriptLibraryView
// ---------------------------------------------------------------------------------------------

TEST_CASE("Script library: a new module is saved and the test pad evaluates it", "[panels][script-library]")
{
    Panels p;
    auto& library = *p.library;

    click(library, "newModuleButton");
    auto* code = library.findChild<QPlainTextEdit*>("moduleCode");
    REQUIRE(code != nullptr);
    code->setPlainText("export function twice(x) {\n  return x * 2;\n}");
    click(library, "saveButton");

    const auto& functions = p.model().customFunctions();
    REQUIRE(functions.size() == 1);
    REQUIRE(functions.front().name.rfind("模块", 0) == 0);
    REQUIRE(functions.front().code.find("twice") != std::string::npos);

    auto* expression = library.findChild<QLineEdit*>("testExpression");
    auto* result = library.findChild<QLabel*>("testResult");
    auto* button = library.findChild<QPushButton*>("testButton");
    REQUIRE(expression != nullptr);
    REQUIRE(result != nullptr);
    REQUIRE(button != nullptr);
    expression->setText("twice(21)");
    button->click();
    REQUIRE(result->text().contains("42"));
}

TEST_CASE("Script library: the dependents list names the formula columns that call the module", "[panels][script-library]")
{
    Panels p;
    auto& library = *p.library;
    ousia::core::Table& grid = p.table();

    click(library, "newModuleButton");
    auto* code = library.findChild<QPlainTextEdit*>("moduleCode");
    REQUIRE(code != nullptr);
    code->setPlainText("export function twice(x) {\n  return x * 2;\n}");
    click(library, "saveButton");

    // A column whose formula calls the module.
    const ousia::core::ColumnKey column{grid.id(), grid.colIdAt(1)};
    REQUIRE(p.session->execute(std::make_unique<ousia::app::SetColumnFormulaCommand>(column, "twice(A1)")));

    auto* dependents = library.findChild<QListWidget*>("dependentsList");
    REQUIRE(dependents != nullptr);
    bool found = false;
    QString items;
    for (int i = 0; i < dependents->count(); ++i) {
        items += dependents->item(i)->text() + "\n";
        if (dependents->item(i)->text().contains(QString::fromUtf8(" 列 B")) && dependents->item(i)->text().contains("twice")) {
            found = true;
        }
    }
    INFO("dependents list: " << items.toStdString());
    REQUIRE(found);
    // The entry knows the column it names, and the row a double click goes to.
    bool rightColumn = false;
    for (int i = 0; i < dependents->count(); ++i) {
        if (dependents->item(i)->data(Qt::UserRole).toLongLong() == static_cast<qint64>(grid.id())
            && dependents->item(i)->data(Qt::UserRole + 2).toInt() == 1
            && dependents->item(i)->data(Qt::UserRole + 1).toInt() == grid.firstBodyRow()) {
            rightColumn = true;
        }
    }
    REQUIRE(rightColumn);
}

TEST_CASE("Script library: a module with a syntax error raises a message on save", "[panels][script-library]")
{
    Panels p;
    auto& library = *p.library;

    QStringList messages;
    QObject::connect(&library, &ousia::ui::ScriptLibraryView::messageRaised, &library,
        [&messages](const QString& text) { messages << text; });

    click(library, "newModuleButton");
    auto* code = library.findChild<QPlainTextEdit*>("moduleCode");
    REQUIRE(code != nullptr);
    code->setPlainText("function broken( { return 1;");
    click(library, "saveButton");

    // The command kept the module, but it did not load: a message said so.
    REQUIRE(p.model().customFunctions().size() == 1);
    auto* status = library.findChild<QLabel*>("statusLabel");
    REQUIRE(status != nullptr);
    INFO("status: " << status->text().toStdString());
    REQUIRE((!messages.isEmpty() || status->text().contains("没有加载成功")));
}

// ---------------------------------------------------------------------------------------------
// SqlWorkbenchView
// ---------------------------------------------------------------------------------------------

TEST_CASE("SQL workbench: SUM over the document fills the result view", "[panels][sql-workbench]")
{
    Panels p;
    auto& workbench = *p.workbench;

    p.writeCell(0, 0, Panels::text("数量"));
    p.writeCell(1, 0, Panels::number(10));
    p.writeCell(2, 0, Panels::number(20));
    p.writeCell(3, 0, Panels::number(30));

    auto* editor = workbench.findChild<QPlainTextEdit*>("sqlEditor");
    auto* run = workbench.findChild<QPushButton*>("runButton");
    auto* result = workbench.findChild<QTableWidget*>("resultView");
    auto* status = workbench.findChild<QLabel*>("statusLabel");
    REQUIRE(editor != nullptr);
    REQUIRE(run != nullptr);
    REQUIRE(result != nullptr);
    REQUIRE(status != nullptr);

    editor->setPlainText("SELECT SUM(数量) AS total FROM \"概览::表格\"");
    run->click();

    REQUIRE(result->columnCount() == 1);
    REQUIRE(result->rowCount() == 1);
    REQUIRE(result->horizontalHeaderItem(0) != nullptr);
    REQUIRE(result->horizontalHeaderItem(0)->text() == "total");
    REQUIRE(result->item(0, 0) != nullptr);
    REQUIRE(result->item(0, 0)->text() == "60");
    INFO("status: " << status->text().toStdString());
    REQUIRE(status->text().contains("1 行"));
}

TEST_CASE("SQL workbench: a failing statement shows its label in the status line", "[panels][sql-workbench]")
{
    Panels p;
    auto& workbench = *p.workbench;
    auto* editor = workbench.findChild<QPlainTextEdit*>("sqlEditor");
    auto* run = workbench.findChild<QPushButton*>("runButton");
    auto* status = workbench.findChild<QLabel*>("statusLabel");
    REQUIRE(editor != nullptr);
    REQUIRE(run != nullptr);
    REQUIRE(status != nullptr);

    editor->setPlainText("SELECT * FROM 没有这张表");
    run->click();
    INFO("status: " << status->text().toStdString());
    REQUIRE(status->text().contains("表或列不存在"));
}

TEST_CASE("SQL workbench: creating a query table adds the object with its result", "[panels][sql-workbench]")
{
    Panels p;
    auto& workbench = *p.workbench;

    p.writeCell(0, 0, Panels::text("数量"));
    p.writeCell(1, 0, Panels::number(10));
    p.writeCell(2, 0, Panels::number(20));
    p.writeCell(3, 0, Panels::number(30));

    auto* editor = workbench.findChild<QPlainTextEdit*>("sqlEditor");
    auto* create = workbench.findChild<QPushButton*>("createQueryTableButton");
    REQUIRE(editor != nullptr);
    REQUIRE(create != nullptr);

    const std::string statement = "SELECT SUM(数量) AS total FROM \"概览::表格\"";
    editor->setPlainText(QString::fromStdString(statement));
    create->click();

    ousia::core::QueryTable* added = nullptr;
    for (const auto& sheet : p.model().sheets()) {
        for (const auto& object : sheet.objects) {
            added = dynamic_cast<ousia::core::QueryTable*>(object.get());
            if (added != nullptr) {
                break;
            }
        }
    }
    REQUIRE(added != nullptr);
    REQUIRE(added->sqlText == statement);
    REQUIRE(added->rowCount() == 2); // synthetic header + one result row
    REQUIRE(added->valueAt(1, 0).toPlainString() == "60");
    REQUIRE(added->lastError.empty());
}
