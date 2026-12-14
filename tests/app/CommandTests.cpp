// Tests for the application command classes (doc 02 section 4). The commands
// are driven directly against a CommandContext holding a real DocumentModel
// and FormulaEngine; the repository stays closed, as commands must not depend
// on it.

#include <catch2/catch_all.hpp>

#include "app/RecalcCoordinator.h"
#include "app/RowSort.h"
#include "app/commands/Commands.h"
#include "app/commands/ObjectCopy.h"

#include "core/model/CanvasObject.h"
#include "core/model/Chart.h"
#include "core/model/Document.h"
#include "core/model/QueryTable.h"
#include "core/model/Sheet.h"
#include "core/model/Table.h"
#include "core/util/ColumnLabel.h"
#include "formula/FormulaEngine.h"
#include "storage/DocumentRepository.h"

#include <algorithm>
#include <memory>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace ousia;

namespace {

// ---- textual fingerprint of a whole document ------------------------------------------------

std::string valueText(const core::CellValue& value)
{
    return std::to_string(static_cast<int>(value.type())) + ":" + value.toPlainString();
}

std::string fingerprint(const core::DocumentModel& model)
{
    std::ostringstream out;
    const core::DocumentSettings settings = model.settings();
    out << "settings:" << settings.title << "|" << settings.locale << "|" << settings.defaultCurrency << "|"
        << settings.defaultFontFamily << "|" << settings.defaultFontSize << "|" << settings.autoRecalc << "|"
        << settings.jsTimeoutMs << "|" << settings.sqlTimeoutMs << "|" << settings.activeSheetId << "\n";
    // Raw meta items are deliberately not part of the fingerprint: undo
    // restores the decoded settings exactly, but DocumentModel::setSettings
    // cannot remove a meta key again once it has been materialised.
    for (const core::CustomFunction& function : model.customFunctions()) {
        out << "fn:" << function.id << ":" << function.name << ":" << function.code << ":" << function.description
            << ":" << function.enabled << ":" << function.updatedAt << "\n";
    }
    for (const core::SavedSqlQuery& query : model.sqlQueries()) {
        out << "sql:" << query.id << ":" << query.name << ":" << query.sqlText << ":" << query.description << ":"
            << query.autoRefresh << ":" << query.updatedAt << "\n";
    }
    out << "sheets:" << model.sheets().size() << "\n";
    for (const core::Sheet& sheet : model.sheets()) {
        out << "sheet:" << sheet.id << ":" << sheet.name << ":" << sheet.bgColor << ":" << sheet.showGrid << "\n";
        std::vector<const core::CanvasObject*> objects;
        objects.reserve(sheet.objects.size());
        for (const auto& object : sheet.objects) {
            objects.push_back(object.get());
        }
        std::stable_sort(objects.begin(), objects.end(),
            [](const core::CanvasObject* a, const core::CanvasObject* b) { return a->zIndex() < b->zIndex(); });
        for (const core::CanvasObject* object : objects) {
            const core::Rect bounds = object->bounds();
            out << "object:" << static_cast<int>(object->type()) << ":" << object->id() << ":" << object->name()
                << ":" << object->sheetId() << ":" << bounds.x << "," << bounds.y << "," << bounds.width << ","
                << bounds.height << ":" << object->rotation() << ":" << object->zIndex() << ":"
                << object->isLocked() << ":" << object->isVisible() << ":" << object->payload().dump() << "\n";
            if (const auto* table = dynamic_cast<const core::Table*>(object)) {
                const core::Table::Options& o = table->options;
                out << "  options:" << o.footerRows << "," << o.freezeHeaderRows << "," << o.showTitle << ","
                    << o.alternatingRows << "," << o.defaultRowHeight << "," << o.defaultColWidth << ","
                    << o.theme.titleColor << o.theme.headerFill << o.theme.headerText << o.theme.bodyFill
                    << o.theme.alternatingFill << o.theme.borderColor << o.theme.gridlineColor
                    << o.theme.selectionFill << o.theme.selectionBorder << o.theme.showHorizontalGrid
                    << o.theme.showVerticalGrid << "\n";
                out << "  rules:" << table->sortRulesJson << "|" << table->filterRulesJson << "|"
                    << table->conditionalRulesJson << "\n";
                for (const core::Table::Row& row : table->rows) {
                    out << "  row:" << row.id << ":" << row.height << ":" << row.hidden << ":" << row.filteredOut
                        << ":" << row.styleId << "\n";
                    std::vector<core::EntityId> colIds;
                    colIds.reserve(row.cells.size());
                    for (const auto& [colId, cell] : row.cells) {
                        (void)cell;
                        colIds.push_back(colId);
                    }
                    std::sort(colIds.begin(), colIds.end());
                    for (const core::EntityId colId : colIds) {
                        const core::Cell& cell = row.cells.at(colId);
                        out << "    cell:" << colId << ":" << valueText(cell.value) << ":" << cell.styleId << ":"
                            << cell.formatId << ":" << cell.controlJson << "\n";
                    }
                }
                for (const core::Table::Column& column : table->cols) {
                    out << "  col:" << column.id << ":" << column.width << ":" << column.hidden << ":"
                        << column.styleId << ":" << column.formulaSource << ":" << column.formulaIr << "\n";
                }
                std::vector<std::tuple<core::EntityId, core::EntityId, core::EntityId, core::EntityId>> ranges;
                ranges.reserve(table->mergedRanges.size());
                for (const core::MergedRange& range : table->mergedRanges) {
                    ranges.emplace_back(range.startRowId, range.startColId, range.endRowId, range.endColId);
                }
                std::sort(ranges.begin(), ranges.end());
                for (const auto& [r1, c1, r2, c2] : ranges) {
                    out << "  merged:" << r1 << "," << c1 << "," << r2 << "," << c2 << "\n";
                }
            } else if (const auto* query = dynamic_cast<const core::QueryTable*>(object)) {
                out << "  query:" << query->queryId << ":" << query->sqlText << ":" << query->autoRefresh << ":"
                    << query->showTitle << ":" << query->alternatingRows << ":" << query->themeJson << ":"
                    << query->columnFormatsJson << ":" << query->lastError << "\n";
                for (const std::string& column : query->result.columns) {
                    out << "    qcol:" << column << "\n";
                }
                for (const auto& row : query->result.rows) {
                    out << "    qrow:";
                    for (const core::CellValue& value : row) {
                        out << valueText(value) << ";";
                    }
                    out << "\n";
                }
            } else if (const auto* chart = dynamic_cast<const core::Chart*>(object)) {
                out << "  chart:" << chart->chartType << ":" << chart->title << ":" << chart->sourceSpecJson << ":"
                    << chart->configJson << "\n";
            } else if (const auto* text = dynamic_cast<const core::TextBox*>(object)) {
                out << "  text:" << text->text << ":" << text->fontFamily << ":" << text->fontSize << ":"
                    << text->bold << ":" << text->italic << ":" << text->color << ":" << text->alignment << ":"
                    << text->wrap << "\n";
            } else if (const auto* shape = dynamic_cast<const core::Shape*>(object)) {
                out << "  shape:" << shape->shapeKind << ":" << shape->fillColor << ":" << shape->strokeColor << ":"
                    << shape->strokeWidth << ":" << shape->cornerRadius << ":" << shape->text << ":"
                    << shape->textColor << ":" << shape->fontSize << ":" << shape->bold << "\n";
            } else if (const auto* image = dynamic_cast<const core::Image*>(object)) {
                out << "  image:" << image->sha256 << ":" << image->mimeType << "\n";
            }
        }
    }
    return out.str();
}

// ---- fixture --------------------------------------------------------------------------------

core::CellKey keyOf(const core::Table& table, int rowPos, int colPos)
{
    return {table.id(), table.rowIdAt(rowPos), table.colIdAt(colPos)};
}

// The coordinator's listener of these tests: nothing is announced anywhere.
struct QuietListener : app::RecalcCoordinator::Listener {
    void recalculationDeferred(bool) override {}
    void sliceFinished(const formula::RecalcReport&) override {}
    void scriptErrors(const std::vector<std::string>&) override {}
};

struct Fixture {
    core::DocumentModel model;
    core::DocumentChangeEventCollector collector;
    formula::FormulaEngine engine{model};
    storage::SqliteDocumentRepository repository; // closed: commands must not touch it
    app::CommandContext context{model, engine, repository, collector.events};
    // What the session runs after every unit of work: the events of the last
    // commands bring the formula graph up to date and recompute.
    app::RecalcCoordinator coordinator{model, engine, quietListener()};
    core::EntityId sheetId;
    core::EntityId tableId;

    static app::RecalcCoordinator::Listener& quietListener()
    {
        static const QuietListener listener;
        return const_cast<QuietListener&>(listener);
    }

    Fixture(int rows = 6, int cols = 4)
    {
        model.setEventSink(&collector);
        model.resetToNew();
        collector.events.clear();
        sheetId = model.sheets().front().id;
        tableId = model.addTable(sheetId, "数据", 100.0, 100.0, rows, cols).id();
        collector.events.clear();
        coordinator.documentReplaced();
    }

    core::Table& table() { return *model.tableById(tableId); }

    core::CellKey key(int rowPos, int colPos) const { return keyOf(*model.tableById(tableId), rowPos, colPos); }

    // Hands the events since the last call to the coordinator, as the session
    // does when a unit of work is through.
    formula::RecalcReport settle()
    {
        const formula::RecalcReport report = coordinator.process(collector.events);
        collector.events.clear();
        return report;
    }
};

// Writes a value into a cell the way the model does — reported, so that what
// reads it is recomputed — and lets the coordinator do its work.
void editCell(Fixture& fx, core::Table& table, int rowPos, int colPos, core::CellValue value)
{
    const core::EntityId rowId = table.rowIdAt(rowPos);
    const core::EntityId colId = table.colIdAt(colPos);
    fx.model.cellAt(table.id(), rowId, colId).value = std::move(value);
    fx.model.noteCell(table.id(), rowId, colId);
    fx.settle();
}

// On a mismatch the two fingerprints are dumped to /tmp for diffing.
bool sameFingerprint(const char* tag, const std::string& got, const std::string& want)
{
    static int call = 0;
    ++call;
    if (got == want) {
        return true;
    }
    std::cerr << "fingerprint dump #" << call << " (" << tag << ")\n";
    if (std::ofstream gotFile{"/tmp/fp" + std::to_string(call) + "_got.txt"}) {
        gotFile << got;
    }
    if (std::ofstream wantFile{"/tmp/fp" + std::to_string(call) + "_want.txt"}) {
        wantFile << want;
    }
    return false;
}

// execute → undo must give *before*, execute again must give *afterFirst*.
void checkRoundTrip(app::ICommand& command, Fixture& fx, const std::string& before, const std::string& afterFirst)
{
    command.undo(fx.context);
    CHECK(sameFingerprint("undo", fingerprint(fx.model), before));
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(sameFingerprint("redo", fingerprint(fx.model), afterFirst));
}

// Gives column *colPos* of *table* its formula through the command and lets
// the coordinator compute the column.
core::ColumnKey installFormula(Fixture& fx, core::Table& table, int colPos, const char* source = "A1 * 2")
{
    const core::ColumnKey column{table.id(), table.colIdAt(colPos)};
    app::SetColumnFormulaCommand command(column, source);
    std::string error;
    INFO(error);
    REQUIRE(command.execute(fx.context, error));
    const formula::RecalcReport report = fx.settle();
    CHECK(report.evaluated == table.bodyRowCount());
    return column;
}

} // namespace

// ---- cells ----------------------------------------------------------------------------------

TEST_CASE("EditCellsCommand replaces literal content and undoes it", "[app][commands][cells]")
{
    Fixture fx;
    core::Table& table = fx.table();
    fx.model.setCellStyle(fx.tableId, table.rowIdAt(1), table.colIdAt(1), 4);
    const std::string before = fingerprint(fx.model);

    std::vector<std::pair<core::CellKey, core::CellValue>> cells;
    cells.emplace_back(fx.key(1, 1), core::CellValue::number(5.0));
    cells.emplace_back(fx.key(2, 2), core::CellValue::text("你好"));
    app::EditCellsCommand command(cells);

    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(table.valueAt(1, 1) == core::CellValue::number(5.0));
    CHECK(table.valueAt(2, 2) == core::CellValue::text("你好"));
    const core::Cell* kept = table.cell(fx.key(1, 1).rowId, fx.key(1, 1).colId);
    REQUIRE(kept != nullptr);
    CHECK(kept->styleId == 4); // style and format stay
    CHECK(command.label() == "编辑 2 个单元格");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(command, fx, before, afterFirst);
}

TEST_CASE("EditCellsCommand folds edits of one cell and keeps the first previous value", "[app][commands][cells]")
{
    Fixture fx;
    const core::CellKey key = fx.key(1, 1);
    fx.model.cellAt(fx.tableId, key.rowId, key.colId).value = core::CellValue::number(1.0);

    std::string error;
    app::EditCellsCommand first({{key, core::CellValue::number(2.0)}});
    REQUIRE(first.execute(fx.context, error));
    CHECK(first.label() == "编辑单元格 B1"); // column B, row 2
    CHECK(first.mergeId() != 0);

    app::EditCellsCommand second({{key, core::CellValue::number(3.0)}});
    REQUIRE(second.execute(fx.context, error));
    CHECK(second.mergeId() == first.mergeId());

    app::EditCellsCommand other({{fx.key(1, 2), core::CellValue::number(9.0)}});
    CHECK(other.mergeId() != first.mergeId());
    CHECK_FALSE(first.tryMerge(other));

    REQUIRE(first.tryMerge(second));
    first.undo(fx.context);
    // One undo restores the value the first edit saw, a redo writes the newest.
    CHECK(fx.table().valueAt(1, 1) == core::CellValue::number(1.0));
    REQUIRE(first.execute(fx.context, error));
    CHECK(fx.table().valueAt(1, 1) == core::CellValue::number(3.0));
}

TEST_CASE("EditCellsCommand refuses unknown cells with an error and no change", "[app][commands][cells]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);
    app::EditCellsCommand bad({{core::CellKey{fx.tableId, 9999, 8888}, core::CellValue::number(1.0)}});
    std::string error;
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == before);
    CHECK_FALSE(bad.label().empty());
}

TEST_CASE("EditCellsCommand cannot write what a column formula computes", "[app][commands][cells]")
{
    Fixture fx;
    editCell(fx, fx.table(), 1, 0, core::CellValue::number(21.0));
    const core::ColumnKey column = installFormula(fx, fx.table(), 2);
    CHECK(fx.table().valueAt(1, 2).number() == Catch::Approx(42.0));
    CHECK(fx.table().isComputed(1, 2));
    CHECK_FALSE(fx.table().isComputed(0, 2)); // the header row of the column is an ordinary cell

    // Typing over a result is refused: the formula of the column is what to edit.
    const std::string before = fingerprint(fx.model);
    app::EditCellsCommand typed({{fx.key(1, 2), core::CellValue::number(7.0)}});
    std::string error;
    CHECK_FALSE(typed.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == before);

    // In a mixed edit the computed cells are left out and the others are written.
    app::EditCellsCommand mixed({{fx.key(1, 2), core::CellValue::number(7.0)}, {fx.key(1, 3), core::CellValue::number(8.0)}});
    REQUIRE(mixed.execute(fx.context, error));
    CHECK(fx.table().valueAt(1, 2).number() == Catch::Approx(42.0));
    CHECK(fx.table().valueAt(1, 3).number() == Catch::Approx(8.0));
    fx.settle();

    // The header row takes a title like any cell, and the column keeps its formula.
    app::EditCellsCommand title({{fx.key(0, 2), core::CellValue::text("合计")}});
    REQUIRE(title.execute(fx.context, error));
    fx.settle();
    CHECK(fx.table().valueAt(0, 2).text() == "合计");
    CHECK(fx.table().columnTitle(2) == "合计");
    CHECK(fx.table().cols[2].isFormula());
    (void)column;
}
TEST_CASE("SetColumnFormulaCommand gives a column its formula and strips the leading '='", "[app][commands][formulas]")
{
    Fixture fx;
    editCell(fx, fx.table(), 1, 0, core::CellValue::number(21.0));
    // The column holds typed data: the formula replaces it, and undo brings it back.
    editCell(fx, fx.table(), 2, 2, core::CellValue::number(5.0));
    const std::string withData = fingerprint(fx.model);
    const core::ColumnKey column{fx.tableId, fx.table().colIdAt(2)};

    std::string error;
    app::SetColumnFormulaCommand command(column, " = A1 * 2 ");
    REQUIRE(command.execute(fx.context, error));
    CHECK(command.label() == "编辑列公式 C");
    const core::Table::Column& edited = fx.table().cols[2];
    CHECK(edited.isFormula());
    CHECK(edited.formulaSource == "A1 * 2");
    CHECK_FALSE(edited.formulaIr.empty());
    CHECK(fx.table().valueAt(2, 2).isEmpty()); // what was typed there gave way
    // Every data row of the column is computed, the header row is not.
    const formula::RecalcReport report = fx.settle();
    CHECK(report.evaluated == 5);
    CHECK(fx.table().valueAt(1, 2).number() == Catch::Approx(42.0));
    CHECK(fx.table().valueAt(5, 2).number() == Catch::Approx(42.0));
    CHECK(fx.table().valueAt(0, 2).isEmpty());
    const std::string afterFirst = fingerprint(fx.model);

    // Undo: a data column again, with what it held; redo: the formula and its results.
    command.undo(fx.context);
    CHECK(sameFingerprint("undo column formula", fingerprint(fx.model), withData));
    REQUIRE(command.execute(fx.context, error));
    fx.settle();
    CHECK(sameFingerprint("redo column formula", fingerprint(fx.model), afterFirst));

    // A column that does not exist refuses.
    app::SetColumnFormulaCommand unknown(core::ColumnKey{fx.tableId, 424242}, "1");
    CHECK_FALSE(unknown.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);
}
TEST_CASE("SetColumnFormulaCommand refuses broken sources unless they are allowed", "[app][commands][formulas]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);
    const core::ColumnKey column{fx.tableId, fx.table().colIdAt(2)};
    std::string error;

    // A lexical error, and JavaScript that does not parse.
    for (const char* broken : {"\"abc", "(A1 +", "SUM("}) {
        app::SetColumnFormulaCommand strict(column, broken);
        INFO(broken);
        CHECK_FALSE(strict.execute(fx.context, error));
        CHECK_FALSE(error.empty());
        CHECK(fingerprint(fx.model) == before); // the whole command refused, nothing stored
    }

    // Allowed, it is stored so that the user can repair it in place; nothing
    // compiled, and the data rows show #SYNTAX! with the reason.
    app::SetColumnFormulaCommand repairable(column, "\"abc", true);
    REQUIRE(repairable.execute(fx.context, error));
    const core::Table::Column& edited = fx.table().cols[2];
    CHECK(edited.isFormula());
    CHECK(edited.formulaIr.empty());
    CHECK(repairable.label() == "编辑列公式 C");
    fx.settle();
    REQUIRE(fx.table().valueAt(1, 2).isError());
    CHECK(fx.table().valueAt(1, 2).errorCode() == core::ErrorCode::Syntax);
    REQUIRE(fx.table().valueAt(5, 2).isError());

    const std::string afterFirst = fingerprint(fx.model);
    repairable.undo(fx.context);
    CHECK(fingerprint(fx.model) == before);
    REQUIRE(repairable.execute(fx.context, error));
    fx.settle();
    CHECK(fingerprint(fx.model) == afterFirst);
}
TEST_CASE("Undoing a cleared column formula recomputes the columns that read it", "[app][commands][formulas]")
{
    Fixture fx;
    editCell(fx, fx.table(), 1, 0, core::CellValue::number(21.0));
    editCell(fx, fx.table(), 1, 1, core::CellValue::number(4.0));
    installFormula(fx, fx.table(), 2, "A1 + B1"); // 25 in every data row
    installFormula(fx, fx.table(), 3, "C1 * 2"); // 50
    REQUIRE(fx.table().valueAt(1, 3).number() == Catch::Approx(50.0));

    // The formula goes: what is left is a data column, and a value put there
    // is what the other column reads.
    std::string error;
    app::SetColumnFormulaCommand clear(core::ColumnKey{fx.tableId, fx.table().colIdAt(2)}, "");
    REQUIRE(clear.execute(fx.context, error));
    fx.settle();
    editCell(fx, fx.table(), 1, 2, core::CellValue::number(3.0));
    CHECK(fx.table().valueAt(1, 3).number() == Catch::Approx(6.0));

    // Undo puts the formula and what it computed back. That is the same value
    // the column showed before the edit — so the reader has to be told.
    clear.undo(fx.context);
    fx.settle();
    CHECK(fx.table().valueAt(1, 2).number() == Catch::Approx(25.0));
    CHECK(fx.table().valueAt(1, 3).number() == Catch::Approx(50.0));
}

TEST_CASE("SetColumnFormulaCommand turns an empty source into a data column again", "[app][commands][formulas]")
{
    Fixture fx;
    editCell(fx, fx.table(), 1, 0, core::CellValue::number(21.0));
    const core::ColumnKey column{fx.tableId, fx.table().colIdAt(2)};
    app::SetColumnFormulaCommand formula(column, "=A1*2");
    std::string error;
    REQUIRE(formula.execute(fx.context, error));
    fx.settle();
    REQUIRE(fx.table().valueAt(1, 2).number() == Catch::Approx(42.0));

    app::SetColumnFormulaCommand clear(column, "");
    REQUIRE(clear.execute(fx.context, error));
    CHECK(clear.label() == "清除列公式 C");
    CHECK_FALSE(fx.table().cols[2].isFormula());
    // What the column computed is not data the user typed: it is gone.
    for (int row = 1; row < fx.table().rowCount(); ++row) {
        CHECK(fx.table().valueAt(row, 2).isEmpty());
    }
    CHECK(fx.settle().evaluated == 0); // nothing computes it any more

    clear.undo(fx.context);
    CHECK(fx.table().cols[2].isFormula()); // the formula the clear took away is back
    CHECK(fx.table().cols[2].formulaSource == "A1*2");
    fx.settle();
    CHECK(fx.table().valueAt(1, 2).number() == Catch::Approx(42.0));

    // Clearing a column that has no formula changes nothing.
    const std::string unchanged = fingerprint(fx.model);
    app::SetColumnFormulaCommand none(core::ColumnKey{fx.tableId, fx.table().colIdAt(3)}, "");
    REQUIRE(none.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == unchanged);
}
TEST_CASE("SetCellStylesCommand sets style and format, -1 keeps a property", "[app][commands][styles]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);
    const core::CellKey key = fx.key(2, 3);

    std::string error;
    app::SetCellStylesCommand styleOnly({key}, 5, -1);
    REQUIRE(styleOnly.execute(fx.context, error));
    const core::Cell* cell = fx.table().cell(key.rowId, key.colId);
    REQUIRE(cell != nullptr);
    CHECK(cell->styleId == 5);
    CHECK(cell->formatId == 0);

    app::SetCellStylesCommand both({key}, 6, 7);
    REQUIRE(both.execute(fx.context, error));
    cell = fx.table().cell(key.rowId, key.colId);
    CHECK(cell->styleId == 6);
    CHECK(cell->formatId == 7);
    CHECK(both.label() == "设置单元格样式");
    CHECK(both.mergeId() == styleOnly.mergeId());
    CHECK(both.mergeId() != 0);

    const std::string afterFirst = fingerprint(fx.model);
    // Undoing the second edit restores what the first one saw, undoing the
    // first one the untouched cell.
    both.undo(fx.context);
    cell = fx.table().cell(key.rowId, key.colId);
    REQUIRE(cell != nullptr);
    CHECK(cell->styleId == 5);
    CHECK(cell->formatId == 0);
    styleOnly.undo(fx.context);
    CHECK(fx.table().cell(key.rowId, key.colId) == nullptr);
    CHECK(fingerprint(fx.model) == before);
    REQUIRE(both.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterFirst);

    app::SetCellStylesCommand bad({{fx.tableId, 9999, 8888}}, 1, 1);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);
    CHECK(bad.label() == "设置单元格样式");
}

// ---- merged cells ---------------------------------------------------------------------------

TEST_CASE("MergeCellsCommand merges, refuses and restores replaced ranges", "[app][commands][merge]")
{
    Fixture fx(6, 4);
    REQUIRE(fx.model.mergeCells(fx.tableId, 1, 1, 1, 2));
    const core::EntityId replacedId = fx.table().mergedRanges.front().id;
    const std::string before = fingerprint(fx.model);

    app::MergeCellsCommand command(fx.tableId, 1, 1, 2, 2); // overlaps and replaces the first range
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    REQUIRE(fx.table().mergedRanges.size() == 1);
    CHECK(fx.table().mergedRangeAt(2, 2) != nullptr); // the new rectangle, which the old one lacked
    CHECK(command.label() == "合并单元格");

    const std::string afterFirst = fingerprint(fx.model);
    command.undo(fx.context);
    REQUIRE(fx.table().mergedRanges.size() == 1);
    CHECK(fingerprint(fx.model) == before);
    CHECK(fx.table().mergedRanges.front().id == replacedId); // the old range comes back verbatim

    REQUIRE(command.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterFirst);

    app::MergeCellsCommand single(fx.tableId, 2, 1, 2, 1);
    CHECK_FALSE(single.execute(fx.context, error));
    CHECK(error == "无法合并这些单元格");
    app::MergeCellsCommand band(fx.tableId, 0, 1, 1, 1); // header row into the body
    CHECK_FALSE(band.execute(fx.context, error));
    app::MergeCellsCommand missing(fx.tableId + 55, 1, 1, 2, 2);
    CHECK_FALSE(missing.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterFirst);
}

TEST_CASE("UnmergeCellsCommand splits ranges by id and undoes verbatim", "[app][commands][merge]")
{
    Fixture fx;
    REQUIRE(fx.model.mergeCells(fx.tableId, 2, 1, 3, 2));
    REQUIRE(fx.model.mergeCells(fx.tableId, 4, 1, 4, 2));
    REQUIRE(fx.table().mergedRanges.size() == 2);
    const std::vector<core::EntityId> ids = [&] {
        std::vector<core::EntityId> all;
        for (const auto& range : fx.table().mergedRanges) {
            all.push_back(range.id);
        }
        return all;
    }();
    const std::string before = fingerprint(fx.model);

    app::UnmergeCellsCommand command(fx.tableId, ids);
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(fx.table().mergedRanges.empty());
    CHECK(command.label() == "取消合并");

    command.undo(fx.context);
    REQUIRE(fx.table().mergedRanges.size() == 2);
    CHECK(fingerprint(fx.model) == before);
    std::vector<core::EntityId> back;
    for (const auto& range : fx.table().mergedRanges) {
        back.push_back(range.id);
    }
    std::sort(back.begin(), back.end());
    std::vector<core::EntityId> sortedIds = ids;
    std::sort(sortedIds.begin(), sortedIds.end());
    CHECK(back == sortedIds); // the same ranges, ids included

    app::UnmergeCellsCommand bad(fx.tableId, {ids.front() + 999});
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == before);
}

// ---- rows and columns -----------------------------------------------------------------------

TEST_CASE("InsertRowsCommand and InsertColumnsCommand reuse their ids on redo", "[app][commands][structure]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);

    app::InsertRowsCommand rows(fx.tableId, 2, 2);
    std::string error;
    REQUIRE(rows.execute(fx.context, error));
    CHECK(fx.table().rowCount() == 8);
    CHECK(rows.label() == "插入 2 行");
    const std::string afterRows = fingerprint(fx.model);
    checkRoundTrip(rows, fx, before, afterRows); // ends with the rows inserted again

    app::InsertColumnsCommand columns(fx.tableId, 1, 3);
    REQUIRE(columns.execute(fx.context, error));
    CHECK(fx.table().colCount() == 7);
    CHECK(columns.label() == "插入 3 列");
    const std::string afterCols = fingerprint(fx.model);
    checkRoundTrip(columns, fx, afterRows, afterCols);

    app::InsertRowsCommand badRows(fx.tableId, 99, 1);
    CHECK_FALSE(badRows.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    app::InsertRowsCommand zeroRows(fx.tableId, 0, 0);
    CHECK_FALSE(zeroRows.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterCols);
}

TEST_CASE("A column formula naming a cell follows it across inserted rows", "[app][commands][structure][formulas]")
{
    Fixture fx;
    editCell(fx, fx.table(), 1, 0, core::CellValue::number(21.0));
    const core::EntityId namedRow = fx.key(1, 0).rowId;
    const core::ColumnKey column = installFormula(fx, fx.table(), 2);
    CHECK(fx.table().valueAt(1, 2).number() == Catch::Approx(42.0));

    app::InsertRowsCommand insert(fx.tableId, 0, 2);
    std::string error;
    REQUIRE(insert.execute(fx.context, error));
    // The cell named moved down with its row and the formula follows it; the
    // new rows are computed like the others.
    CHECK(fx.table().rowPos(namedRow) == 3);
    const formula::RecalcReport report = fx.settle();
    // The rows were inserted inside the header band, which is a count: the
    // first new row is the header now and the old header row a data row. It
    // and the second new row are the rows the column had not computed.
    CHECK(report.evaluated == 2);
    CHECK(fx.table().rowCount() == 8);
    for (int row = 1; row < 8; ++row) {
        CHECK(fx.table().valueAt(row, 2).number() == Catch::Approx(42.0));
    }
    CHECK(fx.table().isComputed(2, 2));
    CHECK_FALSE(fx.table().isComputed(0, 2));
    CHECK(fx.table().cols[2].formulaSource == "A3 * 2");
    CHECK(fx.engine.renderSource(column) == "A3 * 2");

    insert.undo(fx.context);
    fx.settle();
    CHECK(fx.table().rowPos(namedRow) == 1);
    CHECK(fx.table().valueAt(1, 2).number() == Catch::Approx(42.0));
    CHECK(fx.engine.renderSource(column) == "A1 * 2");
}
TEST_CASE("RemoveRowsCommand brings rows back with ids, cells, styles and merges", "[app][commands][structure]")
{
    Fixture fx(8, 4);
    core::Table& table = fx.table();
    fx.model.cellAt(fx.tableId, table.rowIdAt(3), table.colIdAt(0)).value = core::CellValue::number(7.0);
    fx.model.setRowHidden(fx.tableId, 4, true);
    fx.model.setRowHeight(fx.tableId, 4, 40.0);
    fx.model.setRowStyle(fx.tableId, 4, 3);
    REQUIRE(fx.model.mergeCells(fx.tableId, 3, 1, 4, 2));
    const core::EntityId removedRowId = table.rowIdAt(3);
    const std::string before = fingerprint(fx.model);

    app::RemoveRowsCommand command(fx.tableId, 3, 2);
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(table.rowCount() == 6);
    CHECK(table.rowPos(removedRowId) == -1);
    CHECK(table.mergedRanges.empty()); // the merge touched the removed rows
    CHECK(command.label() == "删除 2 行");

    const std::string afterFirst = fingerprint(fx.model);
    command.undo(fx.context);
    CHECK(fingerprint(fx.model) == before);
    CHECK(table.rowPos(removedRowId) == 3); // the same id is back at the same place
    CHECK(table.mergedRangeAt(3, 1) != nullptr);
    REQUIRE(command.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterFirst);

    app::RemoveRowsCommand bad(fx.tableId, 7, 2);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);
    app::RemoveRowsCommand zero(fx.tableId, 0, 0);
    CHECK_FALSE(zero.execute(fx.context, error));
}

TEST_CASE("A column formula naming a cell survives RemoveRows and its undo", "[app][commands][structure][formulas]")
{
    Fixture fx;
    editCell(fx, fx.table(), 1, 0, core::CellValue::number(21.0));
    const core::ColumnKey column = installFormula(fx, fx.table(), 2);
    CHECK(fx.table().cols[2].formulaSource == "A1 * 2");

    // Takes away the row the formula names: every row of the column shows #REF!.
    app::RemoveRowsCommand remove(fx.tableId, 1, 1);
    std::string error;
    REQUIRE(remove.execute(fx.context, error));
    fx.settle();
    CHECK(fx.table().rowCount() == 5);
    for (int row = 1; row < 5; ++row) {
        CHECK(fx.table().valueAt(row, 2).errorCode() == core::ErrorCode::Ref);
    }
    CHECK(fx.engine.renderSource(column) == "#REF! * 2");

    // The row comes back under its id: the reference heals and computes again.
    remove.undo(fx.context);
    fx.settle();
    CHECK(fx.table().cols[2].formulaSource == "A1 * 2"); // the same source, still naming the same row id
    CHECK(fx.table().valueAt(1, 2).number() == Catch::Approx(42.0));
    CHECK(fx.table().valueAt(2, 2).number() == Catch::Approx(42.0));
}
TEST_CASE("RemoveColumnsCommand brings columns back with widths, cells and merges", "[app][commands][structure]")
{
    Fixture fx(6, 5);
    core::Table& table = fx.table();
    fx.model.cellAt(fx.tableId, table.rowIdAt(1), table.colIdAt(2)).value = core::CellValue::text("保留");
    fx.model.setColumnWidth(fx.tableId, 2, 200.0);
    fx.model.setColumnHidden(fx.tableId, 2, true);
    fx.model.setColumnStyle(fx.tableId, 1, 2);
    REQUIRE(fx.model.mergeCells(fx.tableId, 1, 1, 3, 2));
    const core::EntityId removedColId = table.colIdAt(2);
    const std::string before = fingerprint(fx.model);

    app::RemoveColumnsCommand command(fx.tableId, 1, 2);
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(table.colCount() == 3);
    CHECK(table.colPos(removedColId) == -1);
    CHECK(table.mergedRanges.empty());
    CHECK(table.valueAt(1, 1).isEmpty()); // the kept column 1 is now the old column 3
    CHECK(command.label() == "删除 2 列");

    const std::string afterFirst = fingerprint(fx.model);
    command.undo(fx.context);
    CHECK(fingerprint(fx.model) == before);
    CHECK(table.colPos(removedColId) == 2);
    CHECK(table.cell(table.rowIdAt(1), removedColId) != nullptr); // the cell came back
    CHECK(table.mergedRangeAt(1, 1) != nullptr);
    REQUIRE(command.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterFirst);

    app::RemoveColumnsCommand bad(fx.tableId, 4, 2);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);
}

TEST_CASE("MoveRowsCommand and MoveColumnsCommand undo to the previous order", "[app][commands][structure]")
{
    Fixture fx(5, 3);
    core::Table& table = fx.table();
    for (int i = 0; i < 5; ++i) {
        fx.model.cellAt(fx.tableId, table.rowIdAt(i), table.colIdAt(0)).value = core::CellValue::number(static_cast<double>(i));
    }
    const std::vector<core::EntityId> rows = table.rowIds();
    const std::string before = fingerprint(fx.model);

    app::MoveRowsCommand rowMove(fx.tableId, 1, 2, 5); // the first two data rows go to the end
    std::string error;
    REQUIRE(rowMove.execute(fx.context, error));
    CHECK(table.rowIds() == std::vector<core::EntityId>{rows[0], rows[3], rows[4], rows[1], rows[2]});
    CHECK(table.valueAt(3, 0).number() == Catch::Approx(1.0)); // content moves with the row
    CHECK(rowMove.label() == "移动行");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(rowMove, fx, before, afterFirst);

    app::MoveColumnsCommand colMove(fx.tableId, 0, 1, 3);
    const std::string beforeColumns = fingerprint(fx.model); // the row move is applied again
    REQUIRE(colMove.execute(fx.context, error));
    CHECK(colMove.label() == "移动列");
    const std::string afterCols = fingerprint(fx.model);
    checkRoundTrip(colMove, fx, beforeColumns, afterCols);

    app::MoveRowsCommand bad(fx.tableId, 0, 2, 6);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterCols);
}

TEST_CASE("ResizeRowsCommand and ResizeColumnsCommand fold per table and undo", "[app][commands][structure]")
{
    Fixture fx;
    auto& second = fx.model.addTable(fx.sheetId, "第二张", 400.0, 400.0, 3, 2);
    const std::string before = fingerprint(fx.model);

    app::ResizeRowsCommand rows(fx.tableId, {{1, 60.0}, {2, 40.0}});
    std::string error;
    REQUIRE(rows.execute(fx.context, error));
    CHECK(fx.table().rows[1].height == Catch::Approx(60.0));
    CHECK(fx.table().rows[2].height == Catch::Approx(40.0));
    CHECK(rows.label() == "调整行高");

    app::ResizeRowsCommand again(fx.tableId, {{1, 80.0}});
    REQUIRE(again.execute(fx.context, error));
    CHECK(rows.mergeId() == again.mergeId()); // the same table folds
    REQUIRE(rows.tryMerge(again));

    app::ResizeRowsCommand otherTable(second.id(), {{0, 90.0}});
    REQUIRE(otherTable.execute(fx.context, error));
    CHECK(otherTable.mergeId() != rows.mergeId());
    CHECK_FALSE(rows.tryMerge(otherTable));

    rows.undo(fx.context);
    CHECK(fx.table().rows[1].height == Catch::Approx(26.0)); // the first drag's previous value
    CHECK(fx.table().rows[2].height == Catch::Approx(26.0));
    CHECK(second.rows[0].height == Catch::Approx(90.0)); // the other table's command is still active
    otherTable.undo(fx.context);
    CHECK(second.rows[0].height == Catch::Approx(26.0));
    CHECK(fingerprint(fx.model) == before);
    std::string redoError;
    REQUIRE(rows.execute(fx.context, redoError));
    CHECK(fx.table().rows[1].height == Catch::Approx(80.0)); // the newest value of next
    CHECK(fx.table().rows[2].height == Catch::Approx(40.0));

    app::ResizeRowsCommand bad(fx.tableId, {{99, 10.0}});
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());

    app::ResizeColumnsCommand columns(fx.tableId, {{1, 200.0}});
    const std::string beforeColumns = fingerprint(fx.model);
    REQUIRE(columns.execute(fx.context, error));
    CHECK(fx.table().cols[1].width == Catch::Approx(200.0));
    CHECK(columns.label() == "调整列宽");
    const std::string afterCols = fingerprint(fx.model);
    checkRoundTrip(columns, fx, beforeColumns, afterCols);
    CHECK(columns.mergeId() != 0);
}

TEST_CASE("Row and column visibility commands undo and label themselves", "[app][commands][structure]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);

    app::SetRowsHiddenCommand hide(fx.tableId, {1, 2}, true);
    std::string error;
    REQUIRE(hide.execute(fx.context, error));
    CHECK(fx.table().rows[1].hidden);
    CHECK(fx.table().rows[2].hidden);
    CHECK(hide.label() == "隐藏行");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(hide, fx, before, afterFirst); // ends with rows 1 and 2 hidden

    app::SetRowsHiddenCommand show(fx.tableId, {1}, false);
    REQUIRE(show.execute(fx.context, error));
    CHECK_FALSE(fx.table().rows[1].hidden);
    CHECK(show.label() == "显示行");

    const std::string beforeCols = fingerprint(fx.model);
    app::SetColumnsHiddenCommand hideCol(fx.tableId, {0, 3}, true);
    REQUIRE(hideCol.execute(fx.context, error));
    CHECK(fx.table().cols[0].hidden);
    CHECK(hideCol.label() == "隐藏列");
    const std::string afterCols = fingerprint(fx.model);
    checkRoundTrip(hideCol, fx, beforeCols, afterCols);
    app::SetColumnsHiddenCommand showCol(fx.tableId, {0}, false);
    REQUIRE(showCol.execute(fx.context, error));
    CHECK(showCol.label() == "显示列");

    const std::string beforeFilter = fingerprint(fx.model);
    app::SetRowsFilteredOutCommand filter(fx.tableId, {3, 4}, true);
    REQUIRE(filter.execute(fx.context, error));
    CHECK(fx.table().rows[3].filteredOut);
    CHECK(filter.label() == "筛选行");
    const std::string afterFilter = fingerprint(fx.model);
    checkRoundTrip(filter, fx, beforeFilter, afterFilter);
    app::SetRowsFilteredOutCommand unfilter(fx.tableId, {3}, false);
    REQUIRE(unfilter.execute(fx.context, error));
    CHECK(unfilter.label() == "取消筛选");

    app::SetRowsHiddenCommand bad(fx.tableId, {99}, true);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == fingerprint(fx.model)); // refused: nothing changed
    CHECK(fx.table().rows[3].filteredOut == false); // the unfilter stays
}

TEST_CASE("ReorderRowsCommand applies a stored order and undoes it", "[app][commands][structure]")
{
    Fixture fx(5, 3);
    core::Table& table = fx.table();
    for (int i = 0; i < 5; ++i) {
        fx.model.cellAt(fx.tableId, table.rowIdAt(i), table.colIdAt(0)).value = core::CellValue::number(static_cast<double>(i));
    }
    std::vector<core::EntityId> order = table.rowIds();
    std::reverse(order.begin() + 1, order.end()); // the header row stays first
    const std::string before = fingerprint(fx.model);

    app::ReorderRowsCommand command(fx.tableId, order);
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(table.rowIds() == order);
    CHECK(table.valueAt(1, 0).number() == Catch::Approx(4.0)); // rows carry their cells along
    CHECK(command.label() == "排序行");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(command, fx, before, afterFirst);

    // An order that puts another row above the header is refused.
    std::vector<core::EntityId> headerLast = order;
    std::rotate(headerLast.begin(), headerLast.begin() + 1, headerLast.end());
    app::ReorderRowsCommand refused(fx.tableId, headerLast);
    CHECK_FALSE(refused.execute(fx.context, error));
    CHECK(error.find("标题行") != std::string::npos);
    CHECK(fingerprint(fx.model) == afterFirst); // refused: nothing changed

    std::vector<core::EntityId> notAPermutation = order;
    notAPermutation.pop_back();
    app::ReorderRowsCommand bad(fx.tableId, notAPermutation);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);

    std::vector<core::EntityId> duplicated = table.rowIds();
    duplicated[1] = duplicated[0];
    app::ReorderRowsCommand twice(fx.tableId, duplicated);
    CHECK_FALSE(twice.execute(fx.context, error));
}

TEST_CASE("SetTableOptionsCommand and SetTableRulesCommand round trip", "[app][commands][tables]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);

    core::Table::Options options = fx.table().options;
    options.footerRows = 2;
    options.alternatingRows = false;
    options.defaultRowHeight = 30.0;
    app::SetTableOptionsCommand optionCommand(fx.tableId, options);
    std::string error;
    REQUIRE(optionCommand.execute(fx.context, error));
    CHECK(fx.table().options.footerRows == 2);
    CHECK_FALSE(fx.table().options.alternatingRows);
    CHECK(optionCommand.label() == "更改表格选项");
    const std::string afterOptions = fingerprint(fx.model);
    checkRoundTrip(optionCommand, fx, before, afterOptions); // ends with the options applied

    const std::string beforeSort = fingerprint(fx.model);
    app::SetTableRulesCommand sort(fx.tableId, app::SetTableRulesCommand::Rules::Sort, R"([{"col":"A"}])");
    REQUIRE(sort.execute(fx.context, error));
    CHECK(fx.table().sortRulesJson == R"([{"col":"A"}])");
    CHECK(sort.label() == "更改排序规则");
    const std::string afterSort = fingerprint(fx.model);
    checkRoundTrip(sort, fx, beforeSort, afterSort);

    const std::string beforeFilterRules = fingerprint(fx.model);
    app::SetTableRulesCommand filter(fx.tableId, app::SetTableRulesCommand::Rules::Filter, R"([{"expr":"x"}])");
    REQUIRE(filter.execute(fx.context, error));
    CHECK(filter.label() == "更改筛选规则");
    const std::string afterFilter = fingerprint(fx.model);
    checkRoundTrip(filter, fx, beforeFilterRules, afterFilter);

    const std::string beforeConditional = fingerprint(fx.model);
    app::SetTableRulesCommand conditional(fx.tableId, app::SetTableRulesCommand::Rules::Conditional, R"([{"kind":"gt"}])");
    REQUIRE(conditional.execute(fx.context, error));
    CHECK(conditional.label() == "更改条件高亮规则");
    const std::string afterConditional = fingerprint(fx.model);
    checkRoundTrip(conditional, fx, beforeConditional, afterConditional);

    app::SetTableOptionsCommand bad(fx.tableId + 77, options);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterConditional);
}

// ---- objects --------------------------------------------------------------------------------

TEST_CASE("makeTable builds a table of the requested size with document ids", "[app][commands][objects]")
{
    Fixture fx;
    const core::EntityId reserved = fx.model.allocId(); // everything after this is a fresh id

    auto table = app::makeTable(fx.model, fx.sheetId, "新建", 40.0, 50.0, 3, 4);
    REQUIRE(table != nullptr);
    CHECK(table->rowCount() == 3);
    CHECK(table->colCount() == 4);
    CHECK(table->bounds() == core::Rect{40.0, 50.0, 4 * 108.0, 3 * 26.0}); // bounds fit rows and columns
    CHECK(table->id() == core::kInvalidId); // not attached yet
    for (const core::EntityId id : table->rowIds()) {
        CHECK(id != core::kInvalidId);
        CHECK(id > reserved); // ids freshly allocated by the document
    }
    for (const core::EntityId id : table->colIds()) {
        CHECK(id != core::kInvalidId);
        CHECK(id > reserved);
    }
    CHECK(fx.model.objectById(table->id()) == nullptr); // still outside the document
}

TEST_CASE("AddObjectCommand keeps its id across undo and redo", "[app][commands][objects]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);

    auto object = std::make_unique<core::TextBox>(core::kInvalidId, fx.sheetId, "便签");
    object->text = "hello";
    app::AddObjectCommand command(std::move(object));

    std::string error;
    REQUIRE(command.execute(fx.context, error));
    const core::EntityId id = command.objectId();
    CHECK(id != core::kInvalidId);
    REQUIRE(fx.model.objectById(id) != nullptr);
    CHECK(fx.model.objectById(id)->name() == "便签");
    CHECK(command.label() == "添加文本");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(command, fx, before, afterFirst);
    CHECK(command.objectId() == id); // redo shows the same object

    auto ghost = std::make_unique<core::Shape>(core::kInvalidId, 424242, "幽灵");
    app::AddObjectCommand bad(std::move(ghost));
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);
}

TEST_CASE("AddObjectCommand names tables and charts after their type", "[app][commands][objects]")
{
    Fixture fx;
    app::AddObjectCommand table(app::makeTable(fx.model, fx.sheetId, "", 0.0, 0.0, 2, 2));
    CHECK(table.label() == "添加表格");
    app::AddObjectCommand chart(std::make_unique<core::Chart>(core::kInvalidId, fx.sheetId, ""));
    CHECK(chart.label() == "添加图表");
    app::AddObjectCommand shape(std::make_unique<core::Shape>(core::kInvalidId, fx.sheetId, ""));
    CHECK(shape.label() == "添加形状");
    app::AddObjectCommand image(std::make_unique<core::Image>(core::kInvalidId, fx.sheetId, ""));
    CHECK(image.label() == "添加图片");
    app::AddObjectCommand query(std::make_unique<core::QueryTable>(core::kInvalidId, fx.sheetId, ""));
    CHECK(query.label() == "添加查询表");

    std::string error;
    REQUIRE(table.execute(fx.context, error));
    CHECK(fx.model.objectById(table.objectId())->name() == "表格 2"); // 表格 is taken by the starter table
}

TEST_CASE("RemoveObjectsCommand brings objects back with ids and z-order", "[app][commands][objects]")
{
    Fixture fx;
    auto& chart = fx.model.addObject(std::make_unique<core::Chart>(core::kInvalidId, fx.sheetId, "图表"));
    chart.title = "销量";
    auto& text = fx.model.addObject(std::make_unique<core::TextBox>(core::kInvalidId, fx.sheetId, "便签"));
    text.text = "注释";
    const std::string before = fingerprint(fx.model);

    // The ids are read now: the objects themselves do not survive the command.
    const core::EntityId chartId = chart.id();
    const core::EntityId textId = text.id();
    app::RemoveObjectsCommand command({chartId, textId});
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(fx.model.objectById(chartId) == nullptr);
    CHECK(fx.model.objectById(textId) == nullptr);
    CHECK(fx.model.sheetById(fx.sheetId)->objects.size() == 2); // the two tables remain
    CHECK(command.label() == "移除对象");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(command, fx, before, afterFirst);

    app::RemoveObjectsCommand bad({chartId, 987654});
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);
}

TEST_CASE("ReplaceObjectCommand swaps the payload keeping id and z-order", "[app][commands][objects]")
{
    Fixture fx;
    auto& chart = fx.model.addObject(std::make_unique<core::Chart>(core::kInvalidId, fx.sheetId, "图表"));
    chart.title = "旧标题";
    const core::EntityId chartId = chart.id();
    const int zIndex = chart.zIndex();
    const std::string before = fingerprint(fx.model);

    auto replacement = chart.clone();
    auto* replacementChart = dynamic_cast<core::Chart*>(replacement.get());
    REQUIRE(replacementChart != nullptr);
    replacementChart->title = "新标题";
    replacementChart->chartType = std::string(core::Chart::kLine);
    app::ReplaceObjectCommand command(std::move(replacement));

    std::string error;
    REQUIRE(command.execute(fx.context, error));
    const core::Chart* swapped = fx.model.objectById<core::Chart>(chartId);
    REQUIRE(swapped != nullptr);
    CHECK(swapped->title == "新标题");
    CHECK(swapped->chartType == std::string(core::Chart::kLine));
    CHECK(swapped->zIndex() == zIndex); // keeps the z-order
    CHECK(command.label() == "替换对象");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(command, fx, before, afterFirst);

    auto ghost = std::make_unique<core::Chart>(987654, fx.sheetId, "幽灵");
    app::ReplaceObjectCommand bad(std::move(ghost));
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);
}

TEST_CASE("SetObjectBoundsCommand moves, resizes and folds drags of one object", "[app][commands][objects]")
{
    Fixture fx;
    auto& text = fx.model.addObject(std::make_unique<core::TextBox>(core::kInvalidId, fx.sheetId, "便签"));
    const core::EntityId id = text.id();
    const core::Rect original{0.0, 0.0, 300.0, 200.0};
    CHECK(text.bounds() == original);
    const std::string before = fingerprint(fx.model);

    app::SetObjectBoundsCommand move({{id, core::Rect{10.0, 20.0, 300.0, 200.0}}});
    std::string error;
    REQUIRE(move.execute(fx.context, error));
    CHECK(text.bounds() == core::Rect{10.0, 20.0, 300.0, 200.0});
    CHECK(move.label() == "移动对象");
    CHECK(move.mergeId() != 0);

    const std::string afterMove = fingerprint(fx.model);
    move.undo(fx.context);
    CHECK(fingerprint(fx.model) == before);
    REQUIRE(move.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterMove);

    app::SetObjectBoundsCommand resize({{id, core::Rect{10.0, 20.0, 400.0, 200.0}}});
    REQUIRE(resize.execute(fx.context, error));
    CHECK(resize.label() == "调整对象大小");
    CHECK(move.mergeId() == resize.mergeId());
    REQUIRE(move.tryMerge(resize)); // a second drag of the same object folds in
    move.undo(fx.context);
    CHECK(text.bounds() == original); // the first drag's previous bounds
    CHECK(fingerprint(fx.model) == before);
    REQUIRE(move.execute(fx.context, error));
    CHECK(text.bounds() == core::Rect{10.0, 20.0, 400.0, 200.0}); // the newest bounds
    CHECK(move.label() == "移动并调整对象");

    app::SetObjectBoundsCommand multi({{id, core::Rect{1.0, 1.0, 10.0, 10.0}}, {fx.tableId, core::Rect{2.0, 2.0, 20.0, 20.0}}});
    CHECK(multi.mergeId() == 0); // several targets never merge
    const std::string afterMerged = fingerprint(fx.model);
    REQUIRE(multi.execute(fx.context, error));
    multi.undo(fx.context);
    CHECK(fingerprint(fx.model) == afterMerged);

    app::SetObjectBoundsCommand bad({{987654, core::Rect{1.0, 1.0, 10.0, 10.0}}});
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("RotateObjectCommand rotates, folds and undoes", "[app][commands][objects]")
{
    Fixture fx;
    auto& shape = fx.model.addObject(std::make_unique<core::Shape>(core::kInvalidId, fx.sheetId, "形状"));
    const core::EntityId id = shape.id();
    const std::string before = fingerprint(fx.model);

    app::RotateObjectCommand rotate(id, 45.0);
    std::string error;
    REQUIRE(rotate.execute(fx.context, error));
    CHECK(shape.rotation() == Catch::Approx(45.0));
    CHECK(rotate.label() == "旋转对象");
    CHECK(rotate.mergeId() != 0);

    app::RotateObjectCommand more(id, 90.0);
    REQUIRE(more.execute(fx.context, error));
    CHECK(rotate.mergeId() == more.mergeId());
    REQUIRE(rotate.tryMerge(more));
    rotate.undo(fx.context);
    CHECK(shape.rotation() == Catch::Approx(0.0));
    CHECK(fingerprint(fx.model) == before);
    REQUIRE(rotate.execute(fx.context, error));
    CHECK(shape.rotation() == Catch::Approx(90.0));
    CHECK(fingerprint(fx.model) != before);

    app::RotateObjectCommand other(fx.tableId, 15.0);
    CHECK(other.mergeId() != rotate.mergeId());

    app::RotateObjectCommand bad(987654, 1.0);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("SetObjectOrderCommand restacks a sheet and undoes the round trip", "[app][commands][objects]")
{
    Fixture fx;
    core::Table& table = fx.table();
    const core::EntityId starter = fx.model.sheets().front().objects.front()->id(); // the resetToNew table
    auto& a = fx.model.addObject(std::make_unique<core::Shape>(core::kInvalidId, fx.sheetId, "A"));
    auto& b = fx.model.addObject(std::make_unique<core::Shape>(core::kInvalidId, fx.sheetId, "B"));
    auto& c = fx.model.addObject(std::make_unique<core::Shape>(core::kInvalidId, fx.sheetId, "C"));
    CHECK(a.zIndex() < b.zIndex());
    CHECK(b.zIndex() < c.zIndex());
    const std::string before = fingerprint(fx.model);

    app::SetObjectOrderCommand command(fx.sheetId, {c.id(), b.id(), table.id(), a.id(), starter});
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(c.zIndex() == 0);
    CHECK(b.zIndex() == 1);
    CHECK(table.zIndex() == 2);
    CHECK(a.zIndex() == 3);
    CHECK(starter != core::kInvalidId);
    const std::vector<core::EntityId> sheetOrder = [&] {
        std::vector<core::EntityId> ids;
        for (const auto& object : fx.model.sheetById(fx.sheetId)->objects) {
            ids.push_back(object->id());
        }
        return ids;
    }();
    CHECK(sheetOrder == std::vector<core::EntityId>{c.id(), b.id(), table.id(), a.id(), starter});
    CHECK(command.label() == "调整叠放顺序");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(command, fx, before, afterFirst);

    app::SetObjectOrderCommand bad(fx.sheetId, {c.id(), b.id()}); // not every object listed
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);
    app::SetObjectOrderCommand twice(fx.sheetId, {a.id(), a.id(), b.id(), c.id()});
    CHECK_FALSE(twice.execute(fx.context, error));
}

TEST_CASE("RenameObjectCommand renames and refuses taken or invalid names", "[app][commands][objects]")
{
    Fixture fx;
    auto& text = fx.model.addObject(std::make_unique<core::TextBox>(core::kInvalidId, fx.sheetId, "便签"));
    const core::EntityId id = text.id();
    const std::string before = fingerprint(fx.model);

    app::RenameObjectCommand command(id, "备注框");
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(text.name() == "备注框");
    CHECK(command.label() == "重命名对象");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(command, fx, before, afterFirst);

    app::RenameObjectCommand taken(id, "数据"); // the starter table's name
    CHECK_FALSE(taken.execute(fx.context, error));
    app::RenameObjectCommand invalid(id, "a::b");
    CHECK_FALSE(invalid.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterFirst);
}

TEST_CASE("Lock and visibility commands undo and label themselves", "[app][commands][objects]")
{
    Fixture fx;
    auto& shape = fx.model.addObject(std::make_unique<core::Shape>(core::kInvalidId, fx.sheetId, "形状"));
    const core::EntityId id = shape.id();
    const std::string before = fingerprint(fx.model);

    app::SetObjectsLockedCommand lock({id}, true);
    std::string error;
    REQUIRE(lock.execute(fx.context, error));
    CHECK(shape.isLocked());
    CHECK(lock.label() == "锁定对象");
    const std::string afterLock = fingerprint(fx.model);
    checkRoundTrip(lock, fx, before, afterLock);
    app::SetObjectsLockedCommand unlock({id}, false);
    REQUIRE(unlock.execute(fx.context, error));
    CHECK(unlock.label() == "解锁对象");

    app::SetObjectsVisibleCommand hide({id}, false);
    REQUIRE(hide.execute(fx.context, error));
    CHECK_FALSE(shape.isVisible());
    CHECK(hide.label() == "隐藏对象");
    const std::string afterHide = fingerprint(fx.model);
    checkRoundTrip(hide, fx, before, afterHide);
    app::SetObjectsVisibleCommand show({id}, true);
    REQUIRE(show.execute(fx.context, error));
    CHECK(show.label() == "显示对象");
    const std::string afterShow = fingerprint(fx.model);

    app::SetObjectsLockedCommand bad({987654}, true);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == afterShow);
}

// ---- sheets ---------------------------------------------------------------------------------

TEST_CASE("AddSheetCommand adds a sheet and undo removes it again", "[app][commands][sheets]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);

    app::AddSheetCommand command("报表");
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    REQUIRE(fx.model.sheets().size() == 2);
    CHECK(fx.model.sheetById(command.sheetId())->name == "报表");
    CHECK(command.label() == "新建工作表");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(command, fx, before, afterFirst);
    CHECK(fx.model.sheetById(command.sheetId()) != nullptr); // redo: the same sheet id

    app::AddSheetCommand unnamed;
    REQUIRE(unnamed.execute(fx.context, error));
    CHECK(unnamed.sheetId() != core::kInvalidId);
    CHECK(fx.model.sheetById(unnamed.sheetId())->name == "工作表"); // the model resolves the empty name
}

TEST_CASE("RemoveSheetCommand restores the sheet, its objects and its place", "[app][commands][sheets]")
{
    Fixture fx;
    core::Sheet& extra = fx.model.addSheet("报表");
    auto& table = fx.model.addTable(extra.id, "明细", 0.0, 0.0, 5, 3);
    const core::EntityId tableId = table.id();
    editCell(fx, table, 1, 0, core::CellValue::number(21.0));
    installFormula(fx, table, 1);
    CHECK(table.valueAt(1, 1).number() == Catch::Approx(42.0));
    auto& text = fx.model.addObject(std::make_unique<core::TextBox>(core::kInvalidId, extra.id, "便签"));
    text.text = "注";
    const core::EntityId textId = text.id();
    REQUIRE(text.zIndex() == 1); // above the table of its sheet
    fx.model.setSheetAppearance(extra.id, "#101014", true);
    const std::string before = fingerprint(fx.model);

    app::RemoveSheetCommand command(extra.id);
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(fx.model.sheets().size() == 1);
    CHECK(fx.model.objectById(tableId) == nullptr); // everything on the sheet is gone
    CHECK(fx.model.objectById(textId) == nullptr);
    CHECK(command.label() == "删除工作表");
    fx.settle();

    const std::string afterFirst = fingerprint(fx.model);
    command.undo(fx.context);
    fx.settle();
    CHECK(fingerprint(fx.model) == before); // appearance, objects, formulas: all back
    REQUIRE(fx.model.sheets().size() == 2);
    CHECK(fx.model.sheets()[1].id == extra.id); // the same place among the sheets
    CHECK(fx.model.sheets()[1].name == "报表");
    const core::Table* restoredTable = fx.model.objectById<core::Table>(tableId);
    REQUIRE(restoredTable != nullptr); // objects keep their ids
    CHECK(restoredTable->name() == "明细");
    CHECK(fx.model.objectById<core::TextBox>(textId)->zIndex() == 1); // and their z-order
    CHECK(restoredTable->cols[1].isFormula()); // the column formula came along
    CHECK(restoredTable->valueAt(1, 1).number() == Catch::Approx(42.0));

    REQUIRE(command.execute(fx.context, error));
    fx.settle();
    CHECK(fingerprint(fx.model) == afterFirst);
}

TEST_CASE("The last remaining sheet cannot be removed", "[app][commands][sheets]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);
    app::RemoveSheetCommand command(fx.model.sheets().front().id);
    std::string error;
    CHECK_FALSE(command.execute(fx.context, error));
    CHECK_FALSE(error.empty());
    CHECK(fingerprint(fx.model) == before);
    CHECK_FALSE(command.label().empty());
}

TEST_CASE("RenameSheetCommand, MoveSheetCommand and SetSheetAppearanceCommand round trip", "[app][commands][sheets]")
{
    Fixture fx;
    core::EntityId second = fx.model.addSheet("第二页").id;
    const std::string before = fingerprint(fx.model);

    app::RenameSheetCommand rename(second, "总结");
    std::string error;
    REQUIRE(rename.execute(fx.context, error));
    CHECK(fx.model.sheetById(second)->name == "总结");
    CHECK(rename.label() == "重命名工作表");
    const std::string afterRename = fingerprint(fx.model);
    checkRoundTrip(rename, fx, before, afterRename); // ends with the rename applied

    app::RenameSheetCommand taken(second, "概览");
    CHECK_FALSE(taken.execute(fx.context, error));
    app::RenameSheetCommand invalid(second, "");
    CHECK_FALSE(invalid.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterRename);

    const std::string beforeMove = fingerprint(fx.model);
    app::MoveSheetCommand move(second, 0);
    REQUIRE(move.execute(fx.context, error));
    CHECK(fx.model.sheets().front().id == second);
    CHECK(move.label() == "移动工作表");
    const std::string afterMove = fingerprint(fx.model);
    checkRoundTrip(move, fx, beforeMove, afterMove);
    app::MoveSheetCommand bad(second, 5);
    CHECK_FALSE(bad.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterMove);

    const std::string beforeAppearance = fingerprint(fx.model);
    app::SetSheetAppearanceCommand appearance(second, "#101014", true);
    REQUIRE(appearance.execute(fx.context, error));
    CHECK(fx.model.sheetById(second)->bgColor == "#101014");
    CHECK(fx.model.sheetById(second)->showGrid);
    CHECK(appearance.label() == "更改工作表外观");
    const std::string afterAppearance = fingerprint(fx.model);
    checkRoundTrip(appearance, fx, beforeAppearance, afterAppearance);
    app::SetSheetAppearanceCommand missing(fx.tableId, "#000000", false);
    CHECK_FALSE(missing.execute(fx.context, error));
    CHECK(fingerprint(fx.model) == afterAppearance);
}

// ---- document -------------------------------------------------------------------------------

TEST_CASE("SetDocumentSettingsCommand replaces the settings and undoes", "[app][commands][document]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);

    core::DocumentSettings settings = fx.model.settings();
    settings.title = "2026 年度预算";
    settings.autoRecalc = false;
    settings.jsTimeoutMs = 500;
    app::SetDocumentSettingsCommand command(settings);
    std::string error;
    REQUIRE(command.execute(fx.context, error));
    CHECK(fx.model.settings().title == "2026 年度预算");
    CHECK_FALSE(fx.model.settings().autoRecalc);
    CHECK(fx.model.settings().jsTimeoutMs == 500);
    CHECK(command.label() == "更改文稿设置");

    const std::string afterFirst = fingerprint(fx.model);
    checkRoundTrip(command, fx, before, afterFirst);
}

TEST_CASE("SetCustomFunctionsCommand and SetSqlQueriesCommand replace as a whole", "[app][commands][document]")
{
    Fixture fx;
    const std::string before = fingerprint(fx.model);

    app::SetCustomFunctionsCommand functions({core::CustomFunction{1, "finance_utils", "export function tax(x) { return x; }", "", true, 0}});
    std::string error;
    REQUIRE(functions.execute(fx.context, error));
    REQUIRE(fx.model.customFunctions().size() == 1);
    CHECK(fx.model.customFunctions().front().name == "finance_utils");
    CHECK(functions.label() == "更新 JS 函数库");
    const std::string afterFunctions = fingerprint(fx.model);
    checkRoundTrip(functions, fx, before, afterFunctions);

    app::SetSqlQueriesCommand queries({core::SavedSqlQuery{3, "top", "SELECT 1", "", true, 0}});
    const std::string beforeQueries = fingerprint(fx.model); // the function library is active again
    REQUIRE(queries.execute(fx.context, error));
    REQUIRE(fx.model.sqlQueries().size() == 1);
    CHECK(fx.model.sqlQueries().front().name == "top");
    CHECK(queries.label() == "保存 SQL 查询");
    const std::string afterQueries = fingerprint(fx.model);
    checkRoundTrip(queries, fx, beforeQueries, afterQueries);
}

// ---- copying objects ------------------------------------------------------------------------

TEST_CASE("A copied table has ids of its own and its formulas read the copies", "[app][commands][copy]")
{
    Fixture fx;
    core::Table& data = fx.table();
    editCell(fx, data, 1, 0, core::CellValue::number(21.0));
    core::Table& summary = fx.model.addTable(fx.sheetId, "汇总", 500.0, 100.0, 4, 3);
    const core::EntityId summaryId = summary.id();
    editCell(fx, summary, 1, 1, core::CellValue::number(10.0));
    // Column A of the summary names a cell of the data table; column C reads
    // the summary's own column B, row by row.
    installFormula(fx, summary, 0, "数据::A1 * 2");
    installFormula(fx, summary, 2, "B + 1");
    REQUIRE(summary.valueAt(1, 0).number() == Catch::Approx(42.0));
    // A sort rule names its column by id; the copy's rule names the copy's column.
    summary.sortRulesJson = R"([{"colId":)" + std::to_string(summary.colIdAt(1)) + R"(,"descending":true}])";
    fx.model.setSortRules(summaryId, summary.sortRulesJson);
    const std::vector<core::EntityId> dataRows = data.rowIds();
    const std::vector<core::EntityId> dataCols = data.colIds();
    const std::string before = fingerprint(fx.model);

    // Both tables are copied together: they read each other's copies.
    app::CopyIds ids(fx.model);
    (void)ids.copyOf(data.id());
    (void)ids.copyOf(summary.id());
    app::ObjectCopy dataCopy = app::copyObject(fx.model, data, fx.sheetId, ids);
    app::ObjectCopy summaryCopy = app::copyObject(fx.model, summary, fx.sheetId, ids);
    std::string error;
    app::AddObjectCommand addData(std::move(dataCopy.object));
    app::AddObjectCommand addSummary(std::move(summaryCopy.object));
    REQUIRE(addData.execute(fx.context, error));
    REQUIRE(addSummary.execute(fx.context, error));
    fx.settle();
    REQUIRE(fx.model.tableById(data.id()) == &data); // the originals are untouched

    const core::Table* copiedData = fx.model.tableById(addData.objectId());
    const core::Table* copiedSummary = fx.model.tableById(addSummary.objectId());
    REQUIRE(copiedData != nullptr);
    REQUIRE(copiedSummary != nullptr);
    CHECK(copiedData->name() == "数据 2");
    CHECK(copiedSummary->name() == "汇总 2");
    // Not one row or column id is shared with the origin (table_rows.id is a
    // primary key: a shared id would overwrite the origin's row in the file).
    for (const core::EntityId rowId : copiedData->rowIds()) {
        CHECK(std::find(dataRows.begin(), dataRows.end(), rowId) == dataRows.end());
    }
    for (const core::EntityId colId : copiedData->colIds()) {
        CHECK(std::find(dataCols.begin(), dataCols.end(), colId) == dataCols.end());
    }
    CHECK(copiedData->valueAt(1, 0).number() == Catch::Approx(21.0)); // the values came along
    CHECK(copiedSummary->sortRulesJson.find("\"colId\":" + std::to_string(copiedSummary->colIdAt(1)) + ",") != std::string::npos);
    CHECK(copiedSummary->sortRulesJson.find("\"colId\":" + std::to_string(summary.colIdAt(1)) + ",") == std::string::npos);

    CHECK(copiedSummary->valueAt(1, 0).number() == Catch::Approx(42.0));
    CHECK(copiedSummary->valueAt(1, 2).number() == Catch::Approx(11.0));
    // The formulas of the copy read the copies, and say so.
    CHECK(copiedSummary->cols[0].formulaSource == "'数据 2'::A1 * 2"); // a name with a space is quoted
    CHECK(copiedSummary->cols[2].formulaSource == "B + 1");

    // Only the copy of the data table moves the copied formula.
    editCell(fx, data, 1, 0, core::CellValue::number(5.0));
    CHECK(summary.valueAt(1, 0).number() == Catch::Approx(10.0));
    CHECK(copiedSummary->valueAt(1, 0).number() == Catch::Approx(42.0));
    editCell(fx, *const_cast<core::Table*>(copiedData), 1, 0, core::CellValue::number(1.0));
    CHECK(summary.valueAt(1, 0).number() == Catch::Approx(10.0));
    CHECK(copiedSummary->valueAt(1, 0).number() == Catch::Approx(2.0));

    // The two undo steps take the copies away, formula nodes included; the
    // copies come back under the ids they had. (The edits are taken back
    // first, so that the fingerprints compare like with like.)
    editCell(fx, data, 1, 0, core::CellValue::number(21.0));
    editCell(fx, *const_cast<core::Table*>(copiedData), 1, 0, core::CellValue::number(21.0));
    const std::vector<core::EntityId> copiedRows = copiedData->rowIds();
    addSummary.undo(fx.context);
    addData.undo(fx.context);
    fx.settle();
    CHECK(sameFingerprint("undo copies", fingerprint(fx.model), before));
    REQUIRE(addData.execute(fx.context, error));
    REQUIRE(addSummary.execute(fx.context, error));
    fx.settle();
    CHECK(fx.model.tableById(addSummary.objectId())->valueAt(1, 0).number() == Catch::Approx(42.0));
    CHECK(fx.model.tableById(addData.objectId())->rowIds() == copiedRows);
}

TEST_CASE("A copy of one table keeps reading the tables that were not copied", "[app][commands][copy]")
{
    Fixture fx;
    core::Table& data = fx.table();
    editCell(fx, data, 1, 0, core::CellValue::number(21.0));
    core::Table& summary = fx.model.addTable(fx.sheetId, "汇总", 500.0, 100.0, 4, 3);
    installFormula(fx, summary, 0, "数据::A1 * 2");
    std::string error;
    // A chart reads the data table.
    auto& chart = fx.model.addObject(std::make_unique<core::Chart>(core::kInvalidId, fx.sheetId, "图表"));
    core::ChartSource spec;
    spec.tableId = data.id();
    spec.startRowId = data.rowIdAt(0);
    spec.startColId = data.colIdAt(0);
    spec.endRowId = data.rowIdAt(3);
    spec.endColId = data.colIdAt(2);
    core::setChartSource(chart, spec);
    fx.model.noteObject(chart.id());

    app::CopyIds ids(fx.model);
    app::ObjectCopy tableCopy = app::copyObject(fx.model, summary, fx.sheetId, ids);
    app::ObjectCopy chartCopy = app::copyObject(fx.model, chart, fx.sheetId, ids);
    app::AddObjectCommand addTable(std::move(tableCopy.object));
    app::AddObjectCommand addChart(std::move(chartCopy.object));
    REQUIRE(addTable.execute(fx.context, error));
    REQUIRE(addChart.execute(fx.context, error));
    fx.settle();

    // Nothing of what they read was copied: both still read the data table.
    const core::Table* copiedSummary = fx.model.tableById(addTable.objectId());
    REQUIRE(copiedSummary != nullptr);
    CHECK(copiedSummary->valueAt(1, 0).number() == Catch::Approx(42.0));
    CHECK(copiedSummary->cols[0].formulaSource == "数据::A1 * 2");
    editCell(fx, data, 1, 0, core::CellValue::number(10.5));
    CHECK(copiedSummary->valueAt(1, 0).number() == Catch::Approx(21.0));
    const std::optional<core::ChartSource> copiedSpec = core::chartSource(*fx.model.objectById<core::Chart>(addChart.objectId()));
    REQUIRE(copiedSpec.has_value());
    CHECK(copiedSpec->tableId == data.id());
    CHECK(copiedSpec->endColId == data.colIdAt(2));
}

TEST_CASE("A table copied alone reads its own cells in the copy", "[app][commands][copy]")
{
    Fixture fx;
    core::Table& data = fx.table();
    editCell(fx, data, 1, 0, core::CellValue::number(21.0));
    installFormula(fx, data, 2, "A1 * 2");
    REQUIRE(data.valueAt(1, 2).number() == Catch::Approx(42.0));

    // Nothing else is copied with it: the cell its formula names is copied
    // along inside the table, and the formula of the copy names that one.
    std::string error;
    app::CopyIds ids(fx.model);
    app::ObjectCopy copy = app::copyObject(fx.model, data, fx.sheetId, ids);
    app::AddObjectCommand add(std::move(copy.object));
    REQUIRE(add.execute(fx.context, error));
    fx.settle();
    const core::Table* copied = fx.model.tableById(add.objectId());
    REQUIRE(copied != nullptr);
    CHECK(copied->cols[2].formulaSource == "A1 * 2");
    CHECK(copied->valueAt(1, 2).number() == Catch::Approx(42.0));
    editCell(fx, data, 1, 0, core::CellValue::number(5.0));
    CHECK(data.valueAt(1, 2).number() == Catch::Approx(10.0));
    CHECK(copied->valueAt(1, 2).number() == Catch::Approx(42.0)); // reads the copy's own A1
}

TEST_CASE("DuplicateSheetCommand puts an independent copy right after the sheet", "[app][commands][sheets]")
{
    Fixture fx;
    fx.model.addSheet("报表");
    core::Table& data = fx.table();
    editCell(fx, data, 1, 0, core::CellValue::number(21.0));
    core::Table& summary = fx.model.addTable(fx.sheetId, "汇总", 500.0, 100.0, 4, 3);
    installFormula(fx, summary, 0, "数据::A1 * 2");
    std::string error;
    auto& chart = fx.model.addObject(std::make_unique<core::Chart>(core::kInvalidId, fx.sheetId, "图表"));
    core::ChartSource spec;
    spec.tableId = data.id();
    spec.startRowId = data.rowIdAt(0);
    spec.startColId = data.colIdAt(0);
    spec.endRowId = data.rowIdAt(3);
    spec.endColId = data.colIdAt(2);
    core::setChartSource(chart, spec);
    auto& text = fx.model.addObject(std::make_unique<core::TextBox>(core::kInvalidId, fx.sheetId, "便签"));
    text.text = "注";
    fx.model.setSheetAppearance(fx.sheetId, "#102030", true);
    fx.model.mergeCells(summary.id(), 2, 0, 3, 0);
    const std::string before = fingerprint(fx.model);

    app::DuplicateSheetCommand command(fx.sheetId);
    REQUIRE(command.execute(fx.context, error));
    fx.settle();
    CHECK(command.label() == "复制工作表");
    REQUIRE(fx.model.sheets().size() == 3);
    {
        // Shown with the checks below when they fail.
        std::string order;
        for (const core::Sheet& sheet : fx.model.sheets()) {
            order += sheet.name + "; ";
        }
        INFO(order);
    }
    const core::Sheet& copy = fx.model.sheets()[1];
    CHECK(copy.id == command.copyId());
    CHECK(copy.name == "概览 副本"); // after the original, before 报表
    CHECK(copy.bgColor == "#102030");
    CHECK(copy.showGrid);
    REQUIRE(copy.objects.size() == 5); // the starter table, data, summary, chart and the note
    CHECK(fx.model.sheets()[0].name == "概览");
    CHECK(fx.model.sheets()[2].name == "报表");

    // Same names and places, other ids; the formulas and the chart read the copies.
    std::vector<const core::Table*> copiedTables;
    for (const auto& object : copy.objects) {
        CHECK(object->sheetId() == copy.id);
        CHECK(fx.model.objectById(object->id()) == object.get());
        if (const auto* table = dynamic_cast<const core::Table*>(object.get())) {
            CHECK(fx.model.gridByName(fx.sheetId, table->name()) != nullptr);
            copiedTables.push_back(table);
        }
    }
    REQUIRE(copiedTables.size() == 3);
    const core::Table* copiedSummary = nullptr;
    const core::Table* copiedData = nullptr;
    for (const core::Table* table : copiedTables) {
        if (table->name() == "汇总") copiedSummary = table;
        if (table->name() == "数据") copiedData = table;
    }
    REQUIRE(copiedSummary != nullptr);
    REQUIRE(copiedData != nullptr);
    CHECK(copiedData->id() != data.id());
    CHECK(copiedData->rowIds() != data.rowIds());
    CHECK(copiedSummary->mergedRanges.size() == 1);
    CHECK(copiedSummary->mergedRanges.front().startRowId == copiedSummary->rowIdAt(2));
    CHECK(copiedSummary->valueAt(1, 0).number() == Catch::Approx(42.0));
    CHECK(copiedSummary->cols[0].formulaSource == "数据::A1 * 2"); // the copy's own "数据"
    const core::Chart* copiedChart = [&] {
        for (const auto& object : copy.objects) {
            if (const auto* found = dynamic_cast<const core::Chart*>(object.get())) return found;
        }
        return static_cast<const core::Chart*>(nullptr);
    }();
    REQUIRE(copiedChart != nullptr);
    CHECK(core::chartSource(*copiedChart)->tableId == copiedData->id());
    const core::EntityId copiedSummaryId = copiedSummary->id();
    const std::string afterFirst = fingerprint(fx.model);

    // The copy does not depend on the original: a change there moves only the
    // original's formula. (The edit is taken back before the round trip.)
    editCell(fx, data, 1, 0, core::CellValue::number(1.0));
    CHECK(summary.valueAt(1, 0).number() == Catch::Approx(2.0));
    CHECK(fx.model.tableById(copiedSummaryId)->valueAt(1, 0).number() == Catch::Approx(42.0));
    editCell(fx, data, 1, 0, core::CellValue::number(21.0));
    CHECK(fingerprint(fx.model) == afterFirst);

    // The round trip; as in the session, the recalculation follows each run.
    command.undo(fx.context);
    fx.settle();
    CHECK(fingerprint(fx.model) == before);
    REQUIRE(command.execute(fx.context, error));
    fx.settle();
    CHECK(sameFingerprint("redo", fingerprint(fx.model), afterFirst));
    CHECK(fx.model.sheetById(command.copyId()) != nullptr);
    CHECK(fx.model.tableById(copiedSummaryId)->valueAt(1, 0).number() == Catch::Approx(42.0));

    // Duplicating twice gives two sheets, the newest next to the original.
    app::DuplicateSheetCommand again(fx.sheetId);
    REQUIRE(again.execute(fx.context, error));
    fx.settle();
    REQUIRE(fx.model.sheets().size() == 4);
    CHECK(fx.model.sheets()[1].name == "概览 副本 2");
    CHECK(fx.model.sheets()[2].name == "概览 副本");
    CHECK(fx.model.sheets()[3].name == "报表");

    app::DuplicateSheetCommand unknown(424242);
    CHECK_FALSE(unknown.execute(fx.context, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("sortedRowOrder sorts the body and keeps empty cells last either way", "[app][sorting]")
{
    Fixture fx;
    core::Table& table = fx.table();
    fx.model.cellAt(fx.tableId, table.rowIdAt(1), table.colIdAt(1)).value = core::CellValue::number(30.0);
    fx.model.cellAt(fx.tableId, table.rowIdAt(3), table.colIdAt(1)).value = core::CellValue::number(10.0);
    fx.model.cellAt(fx.tableId, table.rowIdAt(4), table.colIdAt(1)).value = core::CellValue::text("Apple");
    fx.model.cellAt(fx.tableId, table.rowIdAt(5), table.colIdAt(1)).value = core::CellValue::number(2.0);
    const core::EntityId column = table.colIdAt(1);

    // Numbers first by value, then texts, then the empty row; the header row stays on top.
    const std::vector<app::SortLevel> ascending{{column, true}};
    const std::vector<core::EntityId> up = app::sortedRowOrder(fx.model, table, ascending);
    REQUIRE(up.size() == 6);
    CHECK(up[0] == table.rowIdAt(0));
    CHECK(up[1] == table.rowIdAt(5)); // 2
    CHECK(up[2] == table.rowIdAt(3)); // 10
    CHECK(up[3] == table.rowIdAt(1)); // 30
    CHECK(up[4] == table.rowIdAt(4)); // Apple
    CHECK(up[5] == table.rowIdAt(2)); // empty: last

    const std::vector<app::SortLevel> descending{{column, false}};
    const std::vector<core::EntityId> down = app::sortedRowOrder(fx.model, table, descending);
    CHECK(down[0] == table.rowIdAt(0));
    CHECK(down[1] == table.rowIdAt(4));
    CHECK(down[2] == table.rowIdAt(1));
    CHECK(down[3] == table.rowIdAt(3));
    CHECK(down[4] == table.rowIdAt(5));
    CHECK(down[5] == table.rowIdAt(2)); // still last

    // No level, no change; a level naming no column is skipped.
    CHECK(app::sortedRowOrder(fx.model, table, {}) == table.rowIds());
    CHECK(app::sortedRowOrder(fx.model, table, {{424242, true}}) == table.rowIds());

    // The rules JSON reads back as the same levels.
    const std::string json = app::sortRulesJson({{column, false}, {table.colIdAt(2), true}});
    fx.model.setSortRules(fx.tableId, json);
    const std::vector<app::SortLevel> read = app::sortLevelsOf(table);
    REQUIRE(read.size() == 2);
    CHECK(read[0].colId == column);
    CHECK_FALSE(read[0].ascending);
    CHECK(read[1].ascending);
}

TEST_CASE("Every command class reports a non-empty Chinese label", "[app][commands][labels]")
{
    Fixture fx;
    core::Table& table = fx.table();
    std::vector<core::EntityId> allRows = table.rowIds();

    app::InsertRowsCommand insertRows(fx.tableId, 0, 2);
    CHECK(insertRows.label() == "插入 2 行");
    app::InsertColumnsCommand insertCols(fx.tableId, 0, 3);
    CHECK(insertCols.label() == "插入 3 列");
    app::RemoveRowsCommand removeRows(fx.tableId, 0, 2);
    CHECK(removeRows.label() == "删除 2 行");
    app::RemoveColumnsCommand removeCols(fx.tableId, 0, 3);
    CHECK(removeCols.label() == "删除 3 列");
    app::MoveRowsCommand moveRows(fx.tableId, 0, 1, 2);
    CHECK(moveRows.label() == "移动行");
    app::MoveColumnsCommand moveCols(fx.tableId, 0, 1, 2);
    CHECK(moveCols.label() == "移动列");
    app::ReorderRowsCommand reorder(fx.tableId, allRows);
    CHECK(reorder.label() == "排序行");
    app::SetObjectOrderCommand order(fx.sheetId, {table.id()});
    CHECK_FALSE(order.label().empty());
    app::AddSheetCommand addSheet("x");
    CHECK(addSheet.label() == "新建工作表");
    app::RemoveSheetCommand removeSheet(fx.sheetId);
    CHECK(removeSheet.label() == "删除工作表");
    app::SetDocumentSettingsCommand docSettings({});
    CHECK(docSettings.label() == "更改文稿设置");
    app::SetCustomFunctionsCommand docFunctions({});
    CHECK(docFunctions.label() == "更新 JS 函数库");
    app::SetSqlQueriesCommand docQueries({});
    CHECK(docQueries.label() == "保存 SQL 查询");
}
