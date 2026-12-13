// Tests for ui/services: the clipboard (cells, objects, text interop) and the
// non-native file formats (PDF/PNG/SVG, CSV, JSON, import). Each test runs on
// the offscreen platform against a fresh DocumentSession.

#include <catch2/catch_all.hpp>

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "core/json/Json.h"
#include "core/model/CanvasObject.h"
#include "core/model/Document.h"
#include "core/model/QueryTable.h"
#include "core/model/Style.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"
#include "ui/Theme.h"
#include "ui/TableGraphicsItem.h"
#include "ui/services/Clipboard.h"
#include "ui/services/Export.h"

#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QImage>
#include <QMimeData>
#include <QString>
#include <QTemporaryDir>

#include <memory>
#include <string>
#include <vector>

using namespace ousia;
using ousia::ui::CellRange;
using ousia::ui::ClipboardService;
using ousia::ui::TableGraphicsItem;

namespace {

QApplication& testApp()
{
    static int argc = 1;
    static char name[] = "test";
    static char* argv[] = {name, nullptr};
    static QApplication application(argc, argv);
    return application;
}

core::CellKey keyAt(const core::Table& table, int row, int col)
{
    return core::CellKey{table.id(), table.rowIdAt(row), table.colIdAt(col)};
}

// One fresh untitled document with a 6 x 5 table; a QApplication exists
// before the session and the clipboard service.
struct Fixture {
    QApplication& app;
    app::DocumentSession session;
    ClipboardService clipboard;
    bool failedSignalled = false;
    core::EntityId sheetId = core::kInvalidId;
    core::EntityId tableId = core::kInvalidId;

    Fixture()
        : app(testApp())
        , clipboard(session, QApplication::clipboard())
    {
        QObject::connect(&clipboard, &ClipboardService::failed,
            [this](const QString&) { failedSignalled = true; });
        sheetId = model().sheets().front().id;
        tableId = model().addTable(sheetId, "数据", 100.0, 80.0, 6, 5).id();
    }

    core::DocumentModel& model() { return session.model(); }
    core::Table& table() { return *model().tableById(tableId); }

    // The 2 x 2 copy source: a number, a text and a value with a bold style
    // and a percent format. Column D is a formula column: "A2 * 2" in every
    // data row.
    void fillCopySource()
    {
        core::Table& t = table();
        model().cellAtPos(tableId, 1, 0).value = core::CellValue::number(21.0);
        model().cellAtPos(tableId, 1, 1).value = core::CellValue::text("你好");
        model().cellAtPos(tableId, 2, 1).value = core::CellValue::number(0.125);
        core::CellStyle bold;
        bold.bold = true;
        const std::int32_t boldId = model().internStyle(bold);
        const std::int32_t percentId
            = model().internFormat(core::CellFormat::defaultsFor(core::FormatKind::Percent));
        REQUIRE(session.execute(std::make_unique<app::SetCellStylesCommand>(
            std::vector<core::CellKey>{keyAt(t, 2, 1)}, boldId, percentId)));
        REQUIRE(session.execute(std::make_unique<app::SetColumnFormulaCommand>(
            core::ColumnKey{tableId, t.colIdAt(3)}, "A2 * 2")));
    }

    // A text box on the canvas, added through its command.
    core::EntityId addTextBox()
    {
        auto box = std::make_unique<core::TextBox>(core::kInvalidId, sheetId, "便签");
        box->text = "hello";
        box->setBounds(core::Rect{520.0, 420.0, 160.0, 90.0});
        session.execute(std::make_unique<app::AddObjectCommand>(std::move(box)));
        return model().sheetById(sheetId)->objects.back()->id();
    }
};

int differingPixels(const QImage& image, const QColor& background)
{
    int differing = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y) != background) {
                ++differing;
            }
        }
    }
    return differing;
}

std::string readBinary(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return file.readAll().toStdString();
}

const std::vector<std::unique_ptr<core::CanvasObject>>& sheetObjects(Fixture& f)
{
    return f.model().sheetById(f.sheetId)->objects;
}

} // namespace

// ---- cells -----------------------------------------------------------------------------------

TEST_CASE("Copying cells puts values, styles and formats on the clipboard; a paste leaves formula columns to their formulas",
    "[services][clipboard]")
{
    Fixture f;
    f.fillCopySource();

    // A part of the table: what a formula column computes travels as the
    // value it shows — a formula is a property of the column.
    const CellRange source{1, 0, 2, 1}; // rows 2..3, columns A..B
    REQUIRE(f.clipboard.copyCells(f.tableId, source, ClipboardService::Action::Copy));
    CHECK_FALSE(f.failedSignalled);

    QClipboard* system = QApplication::clipboard();
    REQUIRE(ClipboardService::hasCells(system));
    CHECK(system->mimeData()->hasText());
    CHECK(system->mimeData()->hasHtml());
    CHECK(system->text() == QString::fromUtf8("21\t你好\n\t12.5%"));
    CHECK(system->mimeData()->html().contains("<table>"));

    // Two columns to the right. Column D computes its data rows: the paste
    // gives them their look, and leaves their values to the formula.
    REQUIRE(f.clipboard.pasteCells(f.tableId, 1, 2));
    CHECK_FALSE(f.failedSignalled);
    core::Table& t = f.table();

    CHECK(t.valueAt(1, 2).number() == Catch::Approx(21.0));
    CHECK(t.valueAt(2, 2).isEmpty());
    CHECK(t.valueAt(1, 3).number() == Catch::Approx(42.0)); // not the pasted "你好"
    CHECK(t.valueAt(2, 3).number() == Catch::Approx(42.0)); // nor the pasted 0.125
    CHECK(t.cols[3].formulaSource == "A2 * 2");
    CHECK(t.isComputed(2, 3));

    const core::Cell* styled = t.cell(t.rowIdAt(2), t.colIdAt(3));
    REQUIRE(styled != nullptr);
    CHECK(styled->styleId != 0);
    CHECK(f.model().styles().find(styled->styleId)->bold);
    REQUIRE(styled->formatId != 0);
    CHECK(f.model().formats().find(styled->formatId)->kind == core::FormatKind::Percent);

    // One undo step takes the whole paste back.
    REQUIRE(f.session.undo());
    CHECK(t.cell(t.rowIdAt(1), t.colIdAt(2)) == nullptr);
    CHECK(t.cell(t.rowIdAt(2), t.colIdAt(2)) == nullptr);
    CHECK(t.cell(t.rowIdAt(2), t.colIdAt(3))->styleId == 0);
    CHECK(t.valueAt(1, 3).number() == Catch::Approx(42.0));
}

TEST_CASE("Whole columns carry their formulas with them", "[services][clipboard]")
{
    Fixture f;
    core::Table& t = f.table();
    f.model().cellAtPos(f.tableId, 1, 0).value = core::CellValue::number(21.0);
    f.model().cellAtPos(f.tableId, 1, 1).value = core::CellValue::number(4.0);
    REQUIRE(f.session.execute(std::make_unique<app::SetColumnFormulaCommand>(
        core::ColumnKey{f.tableId, t.colIdAt(2)}, "A + B")));
    REQUIRE(t.valueAt(1, 2).number() == Catch::Approx(25.0));

    // Column C whole, onto column D: D is a formula column now, and what the
    // formula read by its column follows the move.
    REQUIRE(f.clipboard.copyCells(f.tableId, CellRange{0, 2, 5, 2}, ClipboardService::Action::Copy));
    CHECK(QApplication::clipboard()->text() == QString::fromUtf8("\n25\n0\n0\n0\n0"));
    REQUIRE(f.clipboard.pasteCells(f.tableId, 0, 3));
    CHECK_FALSE(f.failedSignalled);
    CHECK(t.cols[3].isFormula());
    CHECK(t.cols[3].formulaSource == "B + C");
    CHECK(t.valueAt(1, 3).number() == Catch::Approx(29.0)); // 4 + 25
    CHECK(t.cols[2].formulaSource == "A + B"); // the source stays

    // A data column pasted over a formula column makes it a data column again.
    REQUIRE(f.clipboard.copyCells(f.tableId, CellRange{0, 0, 5, 0}, ClipboardService::Action::Copy));
    REQUIRE(f.clipboard.pasteCells(f.tableId, 0, 2));
    CHECK_FALSE(f.failedSignalled);
    CHECK_FALSE(t.cols[2].isFormula());
    CHECK(t.valueAt(1, 2).number() == Catch::Approx(21.0));
    for (int row = 2; row < 6; ++row) {
        CHECK(t.valueAt(row, 2).isEmpty());
    }
    CHECK(t.valueAt(1, 3).number() == Catch::Approx(25.0)); // 4 + 21

    // One undo step: the formula column is back, with what it computed.
    REQUIRE(f.session.undo());
    CHECK(t.cols[2].isFormula());
    CHECK(t.cols[2].formulaSource == "A + B");
    CHECK(t.valueAt(1, 2).number() == Catch::Approx(25.0));
    CHECK(t.valueAt(1, 3).number() == Catch::Approx(29.0));
}

TEST_CASE("Cutting cells empties them and undo restores the values", "[services][clipboard]")
{
    Fixture f;
    f.fillCopySource();
    core::Table& t = f.table();

    REQUIRE(f.clipboard.copyCells(f.tableId, CellRange{1, 0, 2, 1}, ClipboardService::Action::Cut));

    // Everything that held a value is empty; the style stays.
    CHECK(t.cell(t.rowIdAt(1), t.colIdAt(0)) == nullptr);
    CHECK(t.cell(t.rowIdAt(1), t.colIdAt(1)) == nullptr);
    const core::Cell* styled = t.cell(t.rowIdAt(2), t.colIdAt(1));
    REQUIRE(styled != nullptr);
    CHECK(styled->value.isEmpty());
    CHECK(styled->styleId != 0);
    CHECK(styled->formatId != 0);

    REQUIRE(f.session.undo());
    CHECK(t.cell(t.rowIdAt(1), t.colIdAt(0))->value.number() == Catch::Approx(21.0));
    CHECK(t.cell(t.rowIdAt(1), t.colIdAt(1))->value.text() == "你好");
    CHECK(t.cell(t.rowIdAt(2), t.colIdAt(1))->value.number() == Catch::Approx(0.125));
}

TEST_CASE("Cutting a whole formula column takes its formula along, and a paste gives it back",
    "[services][clipboard]")
{
    Fixture f;
    f.fillCopySource();
    core::Table& t = f.table();

    REQUIRE(f.clipboard.copyCells(f.tableId, CellRange{0, 3, 5, 3}, ClipboardService::Action::Cut));
    CHECK_FALSE(f.failedSignalled);
    CHECK_FALSE(t.cols[3].isFormula());
    for (int row = 0; row < 6; ++row) {
        CHECK(t.valueAt(row, 3).isEmpty());
    }

    // Onto column E: the formula column is there now.
    REQUIRE(f.clipboard.pasteCells(f.tableId, 0, 4));
    CHECK_FALSE(f.failedSignalled);
    CHECK(t.cols[4].isFormula());
    CHECK(t.cols[4].formulaSource == "A2 * 2");
    for (int row = 1; row < 6; ++row) {
        CHECK(t.valueAt(row, 4).number() == Catch::Approx(42.0));
    }

    // The undo of the cut puts the formula back where it was.
    REQUIRE(f.session.undo());
    REQUIRE(f.session.undo());
    CHECK(t.cols[3].isFormula());
    CHECK(t.valueAt(1, 3).number() == Catch::Approx(42.0));
    CHECK_FALSE(t.cols[4].isFormula());
}

TEST_CASE("Pasting rectangular text reads every field like typed input", "[services][clipboard]")
{
    Fixture f;
    core::Table& t = f.table();

    QClipboard* system = QApplication::clipboard();
    system->setText(QString::fromUtf8("1\thello\n12.5%\tworld"));
    REQUIRE(f.clipboard.pasteCells(f.tableId, 4, 0));

    CHECK(t.cell(t.rowIdAt(4), t.colIdAt(0))->value.number() == Catch::Approx(1.0));
    CHECK(t.cell(t.rowIdAt(4), t.colIdAt(1))->value.text() == "hello");
    const core::Cell* percent = t.cell(t.rowIdAt(5), t.colIdAt(0));
    REQUIRE(percent != nullptr);
    CHECK(percent->value.number() == Catch::Approx(0.125));
    REQUIRE(percent->formatId != 0);
    CHECK(f.model().formats().find(percent->formatId)->kind == core::FormatKind::Percent);
    CHECK(t.cell(t.rowIdAt(5), t.colIdAt(1))->value.text() == "world");

    // Text carries values only: "=1+2" is a formula of no column, and stays
    // the text it is.
    system->setText("=1+2");
    REQUIRE(f.clipboard.pasteCells(f.tableId, 3, 0));
    const core::Cell* formula = t.cell(t.rowIdAt(3), t.colIdAt(0));
    REQUIRE(formula != nullptr);
    CHECK(formula->value.text() == "=1+2");
    CHECK_FALSE(t.isFormulaColumn(0));

    // Each paste is one undo step.
    REQUIRE(f.session.undo());
    CHECK(t.cell(t.rowIdAt(3), t.colIdAt(0)) == nullptr);
    REQUIRE(f.session.undo());
    CHECK(t.cell(t.rowIdAt(4), t.colIdAt(0)) == nullptr);
    CHECK(t.cell(t.rowIdAt(5), t.colIdAt(0)) == nullptr);
    CHECK(t.cell(t.rowIdAt(5), t.colIdAt(1)) == nullptr);
}

TEST_CASE("Pasting past the table edge skips what does not fit", "[services][clipboard]")
{
    Fixture f;
    core::Table& t = f.table();

    QClipboard* system = QApplication::clipboard();
    system->setText("1\t2\t3\n4\t5\t6");
    // Row 5 is the last one and column 4 the last one: two cells fit, the
    // rest is skipped.
    REQUIRE(f.clipboard.pasteCells(f.tableId, 5, 3));
    CHECK(t.cell(t.rowIdAt(5), t.colIdAt(3))->value.number() == Catch::Approx(1.0));
    CHECK(t.cell(t.rowIdAt(5), t.colIdAt(4))->value.number() == Catch::Approx(2.0));
}

TEST_CASE("tableFromText splits rows and fields and ignores a trailing newline", "[services][clipboard]")
{
    using TextGrid = std::vector<std::vector<std::string>>;
    CHECK(ClipboardService::tableFromText("a\tb\r\nc\td\r\n") == TextGrid{{"a", "b"}, {"c", "d"}});
    CHECK(ClipboardService::tableFromText("a\tb\nc\td\n") == TextGrid{{"a", "b"}, {"c", "d"}});
    CHECK(ClipboardService::tableFromText("a\rb") == TextGrid{{"a"}, {"b"}});
    CHECK(ClipboardService::tableFromText("single field") == TextGrid{{"single field"}});
    CHECK(ClipboardService::tableFromText("x\n\n") == TextGrid{{"x"}});
    CHECK(ClipboardService::tableFromText("\"quoted\"\tstays") == TextGrid{{"\"quoted\"", "stays"}});
    CHECK(ClipboardService::tableFromText("").empty());
}

// ---- objects ---------------------------------------------------------------------------------

TEST_CASE("Copying and pasting objects duplicates tables and text boxes in one undo step",
    "[services][clipboard]")
{
    Fixture f;
    f.fillCopySource();
    const core::EntityId boxId = f.addTextBox();
    // The document already carries its starter table; the copy takes the
    // filled table and the text box, and the paste adds two more objects.
    const std::vector<core::EntityId> copiedIds = {f.tableId, boxId};
    const std::size_t before = sheetObjects(f).size();
    REQUIRE(before >= 2);

    QClipboard* system = QApplication::clipboard();
    REQUIRE(f.clipboard.copyObjects({f.tableId, boxId}, ClipboardService::Action::Copy));
    REQUIRE(ClipboardService::hasObjects(system));
    CHECK(system->mimeData()->hasFormat("application/x-ousia-objects"));
    CHECK(system->text().contains("数据"));
    CHECK(system->text().contains("便签"));

    REQUIRE(f.clipboard.pasteObjects(f.sheetId, 120.0, 80.0));
    CHECK_FALSE(f.failedSignalled);
    REQUIRE(sheetObjects(f).size() == before + 2);

    const core::Table* pastedTable = nullptr;
    const core::TextBox* pastedBox = nullptr;
    for (const auto& object : sheetObjects(f)) {
        const bool copied = std::find(copiedIds.begin(), copiedIds.end(), object->id()) != copiedIds.end();
        if (copied) {
            continue;
        }
        if (auto* table = dynamic_cast<core::Table*>(object.get())) {
            pastedTable = table;
        } else if (auto* box = dynamic_cast<core::TextBox*>(object.get())) {
            pastedBox = box;
        }
    }
    REQUIRE(pastedTable != nullptr);
    REQUIRE(pastedBox != nullptr);

    // Free names (only the paste itself holds them now), fresh ids, moved bounds.
    CHECK(pastedTable->name() != "数据");
    CHECK_FALSE(f.model().isObjectNameTaken(f.sheetId, pastedTable->name(), pastedTable->id()));
    CHECK(pastedTable->name() != pastedBox->name());
    CHECK(pastedTable->id() != f.tableId);
    CHECK(pastedTable->x() == Catch::Approx(220.0));
    CHECK(pastedTable->y() == Catch::Approx(160.0));
    CHECK(pastedBox->name() != "便签");
    CHECK(pastedBox->id() != boxId);
    CHECK(pastedBox->x() == Catch::Approx(640.0));
    CHECK(pastedBox->y() == Catch::Approx(500.0));

    // The pasted table carries its cells and the formula of its column,
    // computed for its own rows.
    REQUIRE(pastedTable->cols[3].isFormula());
    CHECK(pastedTable->cols[3].formulaSource == "A2 * 2");
    CHECK(pastedTable->valueAt(1, 3).number() == Catch::Approx(42.0));

    // The copy is independent: its rows are new, and its formula reads them
    // (table_rows.id is a primary key of the document file).
    for (const core::EntityId rowId : pastedTable->rowIds()) {
        CHECK(f.table().rowPos(rowId) == -1);
    }
    REQUIRE(f.session.execute(std::make_unique<app::EditCellsCommand>(
        std::vector<std::pair<core::CellKey, core::CellValue>>{{keyAt(f.table(), 1, 0), core::CellValue::number(5.0)}})));
    CHECK(f.table().valueAt(1, 3).number() == Catch::Approx(10.0));
    CHECK(pastedTable->valueAt(1, 3).number() == Catch::Approx(42.0));
    REQUIRE(f.session.undo()); // the edit

    // One undo step removes everything the paste added.
    REQUIRE(f.session.undo());
    CHECK(sheetObjects(f).size() == before);
}

// ---- files -----------------------------------------------------------------------------------

TEST_CASE("gridToCsv writes the body only and, on request, the bands", "[services][export]")
{
    Fixture f;
    // A small table of its own: one header row, one header column, two body
    // rows and two body columns.
    const core::EntityId gridId = f.model().addTable(f.sheetId, "导出", 700.0, 500.0, 3, 3).id();
    f.model().cellAtPos(gridId, 0, 1).value = core::CellValue::text("Item");
    f.model().cellAtPos(gridId, 0, 2).value = core::CellValue::text("Score");
    f.model().cellAtPos(gridId, 1, 0).value = core::CellValue::text("#1");
    f.model().cellAtPos(gridId, 1, 1).value = core::CellValue::text("alpha");
    f.model().cellAtPos(gridId, 1, 2).value = core::CellValue::number(1.0);
    f.model().cellAtPos(gridId, 2, 0).value = core::CellValue::text("#2");
    f.model().cellAtPos(gridId, 2, 1).value = core::CellValue::text("beta");
    f.model().cellAtPos(gridId, 2, 2).value = core::CellValue::number(2.25);

    QTemporaryDir dir;
    std::string error;
    const QString bodyPath = dir.filePath("body.csv");
    REQUIRE(ui::files::gridToCsv(f.model(), gridId, bodyPath.toStdString(), ',', false, &error));
    CHECK(error.empty());
    CHECK(readBinary(bodyPath) == "alpha,1\r\nbeta,2.25");

    const QString bandsPath = dir.filePath("bands.csv");
    REQUIRE(ui::files::gridToCsv(f.model(), gridId, bandsPath.toStdString(), ',', true, &error));
    CHECK(readBinary(bandsPath) == ",Item,Score\r\n#1,alpha,1\r\n#2,beta,2.25");

    // A query table writes its result; its header row is a band.
    auto query = std::make_unique<core::QueryTable>(core::kInvalidId, f.sheetId, "结果");
    core::QueryResult result;
    result.columns = {"Name", "N"};
    result.rows = {{core::CellValue::text("a"), core::CellValue::number(1.0)},
        {core::CellValue::text("b"), core::CellValue::number(2.0)}};
    query->setResult(result);
    const core::EntityId queryId = f.model().addObject(std::move(query)).id();

    const QString queryBody = dir.filePath("query.csv");
    REQUIRE(ui::files::gridToCsv(f.model(), queryId, queryBody.toStdString(), ',', false, &error));
    CHECK(readBinary(queryBody) == "a,1\r\nb,2");
    const QString queryBands = dir.filePath("query-bands.csv");
    REQUIRE(ui::files::gridToCsv(f.model(), queryId, queryBands.toStdString(), ',', true, &error));
    CHECK(readBinary(queryBands) == "Name,N\r\na,1\r\nb,2");
}

TEST_CASE("Sheet and object exports paint through the canvas items", "[services][export]")
{
    Fixture f;
    f.fillCopySource();
    const core::EntityId boxId = f.addTextBox();
    (void)boxId;

    QTemporaryDir dir;
    std::string error;

    SECTION("PNG of a sheet")
    {
        const QString path = dir.filePath("sheet.png");
        REQUIRE(ui::files::sheetToPng(f.model(), f.sheetId, path.toStdString(), 1.0, &error));
        CHECK(error.empty());
        const QImage image(path);
        REQUIRE_FALSE(image.isNull());
        CHECK(image.width() >= 200);
        CHECK(image.height() >= 100);
        CHECK(differingPixels(image, ui::theme().canvasBackground) > 1000);
    }

    SECTION("PNG of one object at twice the scale")
    {
        const QString path = dir.filePath("object.png");
        REQUIRE(ui::files::objectToPng(f.model(), f.tableId, path.toStdString(), 2.0, &error));
        const QImage image(path);
        REQUIRE_FALSE(image.isNull());
        CHECK(image.width() >= 800);
        CHECK(image.height() >= 200);
        CHECK(differingPixels(image, ui::theme().canvasBackground) > 100);
    }

    SECTION("PDF of a sheet")
    {
        const QString path = dir.filePath("sheet.pdf");
        REQUIRE(ui::files::sheetToPdf(f.model(), f.sheetId, path.toStdString(), &error));
        const std::string bytes = readBinary(path);
        CHECK(bytes.size() > 300);
        CHECK(bytes.compare(0, 4, "%PDF") == 0);
    }

    SECTION("PDF of one object")
    {
        const QString path = dir.filePath("object.pdf");
        REQUIRE(ui::files::objectToPdf(f.model(), f.tableId, path.toStdString(), &error));
        const std::string bytes = readBinary(path);
        CHECK(bytes.size() > 300);
        CHECK(bytes.compare(0, 4, "%PDF") == 0);
    }

    SECTION("SVG of a sheet")
    {
        const QString path = dir.filePath("sheet.svg");
        REQUIRE(ui::files::sheetToSvg(f.model(), f.sheetId, path.toStdString(), &error));
        CHECK(readBinary(path).find("<svg") != std::string::npos);
    }

    SECTION("SVG of one object")
    {
        const QString path = dir.filePath("object.svg");
        REQUIRE(ui::files::objectToSvg(f.model(), boxId, path.toStdString(), &error));
        CHECK(readBinary(path).find("<svg") != std::string::npos);
    }
}

TEST_CASE("documentToJson describes the whole workbook", "[services][export]")
{
    Fixture f;
    f.fillCopySource();
    f.addTextBox();

    QTemporaryDir dir;
    const QString path = dir.filePath("document.json");
    std::string error;
    REQUIRE(ui::files::documentToJson(f.model(), path.toStdString(), &error));

    const auto parsed = core::Json::parse(readBinary(path));
    REQUIRE(parsed.has_value());
    CHECK(parsed->isObject());
    CHECK((*parsed)["title"].toString() == f.model().settings().title);
    REQUIRE((*parsed)["sheets"].size() == 1);
    const core::Json& sheet = (*parsed)["sheets"][0];
    CHECK(sheet["name"].toString() == f.model().sheets().front().name);
    CHECK(sheet["background"].toString() == f.model().sheets().front().bgColor);
    REQUIRE(sheet["objects"].size() == f.model().sheetById(f.sheetId)->objects.size());

    bool sawTable = false;
    bool sawBox = false;
    bool sawDataTable = false;
    for (const core::Json& object : sheet["objects"].elements()) {
        if (object["type"].toString() == "table") {
            sawTable = true;
            REQUIRE(object.contains("grid"));
            CHECK(object["grid"].isArray());
            CHECK(object["grid"].size() >= 1);
            if (object["name"].toString() == "数据") {
                sawDataTable = true;
                CHECK(object["x"].toDouble() == Catch::Approx(100.0));
            }
        } else if (object["type"].toString() == "textbox") {
            sawBox = true;
            CHECK(object.contains("payload"));
            CHECK_FALSE(object.contains("grid"));
        }
    }
    CHECK(sawTable);
    CHECK(sawDataTable);
    CHECK(sawBox);
}

TEST_CASE("importFile reads a CSV into a new table that a second session finds again",
    "[services][export]")
{
    Fixture f;

    QTemporaryDir dir;
    const QString csvPath = dir.filePath("imported.csv");
    {
        QFile csv(csvPath);
        REQUIRE(csv.open(QIODevice::WriteOnly | QIODevice::Truncate));
        csv.write("Name,Score\nalpha,1\nbeta,2.5\n");
    }
    const QString documentPath = dir.filePath("doc.ousia");
    REQUIRE(f.session.saveAs(documentPath.toStdString()));

    std::string error;
    REQUIRE(ui::files::importFile(f.session, csvPath.toStdString(), core::kInvalidId, &error));
    CHECK(error.empty());

    // The imported table sits in the session's document with parsed values.
    core::Grid* imported = f.model().gridByName(f.sheetId, "imported");
    REQUIRE(imported != nullptr);
    CHECK(imported->rowCount() == 3);
    CHECK(imported->valueAt(1, 0).text() == "alpha");
    CHECK(imported->valueAt(1, 1).number() == Catch::Approx(1.0));
    CHECK(imported->valueAt(2, 0).text() == "beta");
    CHECK(imported->valueAt(2, 1).number() == Catch::Approx(2.5));

    // Reopening the file with a second session finds the table again.
    app::DocumentSession second;
    REQUIRE(second.open(documentPath.toStdString()));
    core::Grid* reopened = second.model().gridByName(second.model().sheets().front().id, "imported");
    REQUIRE(reopened != nullptr);
    CHECK(reopened->rowCount() == 3);
    CHECK(reopened->valueAt(1, 0).text() == "alpha");
    CHECK(reopened->valueAt(2, 1).number() == Catch::Approx(2.5));
}
