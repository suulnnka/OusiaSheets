#include <catch2/catch_all.hpp>

#include "FormulaFixture.h"
#include "formula/FormulaEngine.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace ousia::core;
using namespace ousia::formula;

namespace {

bool isError(const CellValue& value, ErrorCode code) { return value.isError() && value.errorCode() == code; }

bool isNumber(const CellValue& value, double expected)
{
    return value.type() == CellValueType::Number && value.number() == expected;
}

bool isText(const CellValue& value, std::string_view expected)
{
    return value.type() == CellValueType::String && value.text() == expected;
}

template <typename T, typename U>
bool contains(const std::vector<T>& items, const U& item)
{
    return std::find(items.begin(), items.end(), item) != items.end();
}

// A formula the engine refused, with the reason.
#define REQUIRE_FORMULA(fixture, col, source) \
    do { \
        const bool accepted = (fixture).setFormula((col), (source)); \
        INFO("compile error: " << (fixture).lastError); \
        REQUIRE(accepted); \
    } while (false)

// The same checks, but a failure shows what the cell holds instead.
#define CHECK_NUM(cell, expected) \
    do { \
        INFO("cell holds: " << (cell).toPlainString()); \
        CHECK(isNumber((cell), (expected))); \
    } while (false)
#define CHECK_NEAR(cell, expected) \
    do { \
        INFO("cell holds: " << (cell).toPlainString()); \
        CHECK(isNear((cell), (expected))); \
    } while (false)
#define CHECK_ERR(cell, expected) \
    do { \
        INFO("cell holds: " << (cell).toPlainString()); \
        CHECK(isError((cell), (expected))); \
    } while (false)
#define CHECK_TEXT(cell, expected) \
    do { \
        INFO("cell holds: " << (cell).toPlainString()); \
        CHECK(isText((cell), (expected))); \
    } while (false)
#define REQUIRE_NUM(cell, expected) \
    do { \
        INFO("cell holds: " << (cell).toPlainString()); \
        REQUIRE(isNumber((cell), (expected))); \
    } while (false)

// For results that are not exactly representable.
bool isNear(const CellValue& value, double expected)
{
    return value.type() == CellValueType::Number && std::fabs(value.number() - expected) < 1e-9;
}

std::string joinLines(const std::vector<std::string>& lines)
{
    std::string out;
    for (const std::string& line : lines) {
        out += line;
        out += " | ";
    }
    return out;
}

// Writable cell of *table* at a visual position.
Cell& cellAt(FormulaFixture& fixture, Table& table, int row, int col)
{
    return fixture.model.cellAt(table.id(), table.rowIdAt(row), table.colIdAt(col));
}

// Sums the first column of a source table; the application's SQL runner in
// miniature.
class SumRunner : public QueryRunner {
public:
    Table* source = nullptr;
    int runs = 0;
    bool fail = false;

    Run run(const QueryTable&) override
    {
        ++runs;
        Run out;
        if (fail) {
            out.error = "near \"SELEC\": syntax error";
            return out;
        }
        double sum = 0.0;
        for (int row = 0; row < source->rowCount(); ++row) {
            sum += source->valueAt(row, 0).numeric().value_or(0.0);
        }
        out.ok = true;
        out.result.columns = {"合计"};
        out.result.rows.push_back({CellValue::number(sum)});
        out.sources.push_back(GridColumnRef{source->id(), source->colIdAt(0)});
        return out;
    }
};

} // namespace

TEST_CASE("A column formula computes every data row from the cells it reads", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(1, 1, 3);
    fixture.setValue(2, 1, 4);

    REQUIRE_FORMULA(fixture, 4, "B1 + B2");
    // Every data row of the column, and only those: the header row is not computed.
    CHECK(fixture.table->isFormulaColumn(4));
    CHECK(fixture.table->cols[4].formulaSource == "B1 + B2");
    CHECK_NUM(fixture.value(1, 4), 7);
    CHECK_NUM(fixture.value(5, 4), 7);
    CHECK(fixture.value(0, 4).isEmpty());
    CHECK(fixture.formulaText(4) == "B1 + B2");

    // Editing an input recomputes the rows that read it and reports them.
    fixture.setValue(1, 1, 10);
    const RecalcReport report = fixture.engine->recalc({fixture.key(1, 1)});
    CHECK_NUM(fixture.value(1, 4), 14);
    CHECK_NUM(fixture.value(8, 4), 14);
    REQUIRE(report.changedCells.size() == 9);
    CHECK(contains(report.changedCells, fixture.key(1, 4)));
    CHECK(report.evaluated == 9);
    CHECK(report.cycles.empty());

    // An edit that does not reach the formula leaves it alone.
    const RecalcReport untouched = fixture.engine->recalc({fixture.key(5, 5)});
    CHECK(untouched.evaluated == 0);
    CHECK(untouched.changedCells.empty());

    // The same value again: computed, but nothing changed downstream.
    fixture.setValue(1, 1, 10);
    const RecalcReport same = fixture.engine->recalc({fixture.key(1, 1)});
    CHECK(same.evaluated == 9);
    CHECK(same.changedCells.empty());
}

TEST_CASE("Recalculation follows dependency order and cuts off unchanged values", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(1, 0, 12);
    REQUIRE_FORMULA(fixture, 1, "A > 10 ? \"高\" : \"低\"");
    REQUIRE_FORMULA(fixture, 2, "B + \"!\"");
    REQUIRE_FORMULA(fixture, 3, "C + C");
    CHECK_TEXT(fixture.value(1, 3), "高!高!");
    CHECK_TEXT(fixture.value(2, 3), "低!低!"); // the row below reads its own, blank, A

    // 12 -> 15 keeps column B at "高": the rows of C and D are skipped.
    fixture.setValue(1, 0, 15);
    RecalcReport report = fixture.engine->recalc({fixture.key(1, 0)});
    CHECK_TEXT(fixture.value(1, 1), "高");
    CHECK(report.evaluated == 1);
    CHECK(report.skipped == 2);
    CHECK(report.changedCells.empty());

    // 15 -> 3 travels all the way.
    fixture.setValue(1, 0, 3);
    report = fixture.engine->recalc({fixture.key(1, 0)});
    CHECK_TEXT(fixture.value(1, 3), "低!低!");
    CHECK(report.evaluated == 3);
    CHECK(report.skipped == 0);
    CHECK(report.changedCells.size() == 3);

    // A fan-in diamond computes the join once.
    FormulaFixture diamond;
    diamond.setValue(1, 0, 1);
    REQUIRE(diamond.setFormula(1, "A + 1"));
    REQUIRE(diamond.setFormula(2, "A + 2"));
    REQUIRE(diamond.setFormula(3, "B + C"));
    CHECK_NUM(diamond.value(1, 3), 5);
    diamond.setValue(1, 0, 5);
    const RecalcReport joined = diamond.engine->recalc({diamond.key(1, 0)});
    CHECK_NUM(diamond.value(1, 3), 13);
    CHECK(joined.evaluated == 3);
    CHECK(joined.changedCells.size() == 3);
}

TEST_CASE("Cell values map to JavaScript values", "[formula][engine]")
{
    FormulaFixture fixture;

    SECTION("blank cells read as null")
    {
        REQUIRE_FORMULA(fixture, 1, "A1 + 5");
        CHECK_NUM(fixture.value(1, 1), 5);
        REQUIRE_FORMULA(fixture, 1, "A1 ?? \"空\"");
        CHECK_TEXT(fixture.value(1, 1), "空");
        REQUIRE_FORMULA(fixture, 1, "A1 == null ? \"yes\" : \"no\"");
        CHECK_TEXT(fixture.value(1, 1), "yes");
    }

    SECTION("text, booleans, dates and durations")
    {
        fixture.setText(1, 0, "订单");
        fixture.setValue(2, 0, 42);
        cellAt(fixture, *fixture.table, 3, 0).value = CellValue::boolean(true);
        cellAt(fixture, *fixture.table, 4, 0).value = CellValue::dateTime(0);
        cellAt(fixture, *fixture.table, 5, 0).value = CellValue::durationMs(90000);

        REQUIRE_FORMULA(fixture, 1, "A1 + \"-\" + A2");
        CHECK_TEXT(fixture.value(1, 1), "订单-42");
        REQUIRE_FORMULA(fixture, 1, "A2 * 2");
        CHECK_NUM(fixture.value(1, 1), 84);
        REQUIRE_FORMULA(fixture, 1, "A3 ? \"是\" : \"否\"");
        CHECK_TEXT(fixture.value(1, 1), "是");
        REQUIRE_FORMULA(fixture, 1, "A4.getFullYear()");
        CHECK_NUM(fixture.value(1, 1), 1970);
        REQUIRE_FORMULA(fixture, 1, "A5 / 1000");
        CHECK_NUM(fixture.value(1, 1), 90);
    }

    SECTION("JSON cells arrive as objects and arrays")
    {
        cellAt(fixture, *fixture.table, 1, 0).value = CellValue::json(R"({"items":[10,20]})");
        REQUIRE_FORMULA(fixture, 1, "A1.items[1] + 1");
        CHECK_NUM(fixture.value(1, 1), 21);
        REQUIRE_FORMULA(fixture, 1, "JSON.stringify(A1)");
        CHECK_TEXT(fixture.value(1, 1), R"({"items":[10,20]})");
    }

    SECTION("results become cell values")
    {
        REQUIRE_FORMULA(fixture, 1, "\"x\" + 1");
        CHECK_TEXT(fixture.value(1, 1), "x1");
        REQUIRE_FORMULA(fixture, 1, "1 < 2");
        CHECK(fixture.value(1, 1).type() == CellValueType::Boolean);
        CHECK(fixture.value(1, 1).boolean());
        REQUIRE_FORMULA(fixture, 1, "new Date(2026, 0, 2)");
        CHECK(fixture.value(1, 1).type() == CellValueType::DateTime);
        REQUIRE_FORMULA(fixture, 1, "[1, 2, 3]");
        CHECK(fixture.value(1, 1).type() == CellValueType::Json);
        CHECK(fixture.value(1, 1).text() == "[1,2,3]");
        REQUIRE_FORMULA(fixture, 1, "({a: 1, b: [true]})");
        CHECK(fixture.value(1, 1).type() == CellValueType::Json);
        CHECK(fixture.value(1, 1).text() == R"({"a":1,"b":[true]})");
        REQUIRE_FORMULA(fixture, 1, "null");
        CHECK(fixture.value(1, 1).isEmpty());
        REQUIRE_FORMULA(fixture, 1, "undefined");
        CHECK(fixture.value(1, 1).isEmpty());
    }

    SECTION("statement blocks are formulas too")
    {
        fixture.setValue(1, 0, 21);
        REQUIRE(fixture.setFormula(1, "{ const a = A1; return a * 2; }"));
        CHECK_NUM(fixture.value(1, 1), 42);
        REQUIRE(fixture.setFormula(1, "let t = 0; for (let i = 1; i <= 3; i++) t += i; return t;"));
        CHECK_NUM(fixture.value(1, 1), 6);
    }

    SECTION("ranges are handed over as views")
    {
        // The comma operator evaluates the view and yields a constant.
        REQUIRE_FORMULA(fixture, 3, "(A1:A3, 7)");
        CHECK_NUM(fixture.value(1, 3), 7);
        fixture.setValue(2, 0, 1);
        // The area is a dependency even though its values are not used.
        const RecalcReport report = fixture.engine->recalc({fixture.key(2, 0)});
        CHECK(report.evaluated == 9);
    }
}

TEST_CASE("A column reads its own column and its neighbours by row offset", "[formula][engine]")
{
    FormulaFixture fixture;
    // Rows 2 to 5 carry amounts; 余额 adds each to what the row above holds.
    fixture.setValue(1, 0, 10);
    fixture.setValue(2, 0, 20);
    fixture.setValue(3, 0, -5);
    fixture.setValue(4, 0, 3);
    REQUIRE_FORMULA(fixture, 3, "(余额$1 ?? 0) + 数量");
    CHECK_NUM(fixture.value(1, 3), 10); // the first data row has nothing above it
    CHECK_NUM(fixture.value(2, 3), 30);
    CHECK_NUM(fixture.value(3, 3), 25);
    CHECK_NUM(fixture.value(4, 3), 28);
    // A blank amount counts as nothing, and the balance carries on.
    CHECK_NUM(fixture.value(5, 3), 28);
    CHECK_NUM(fixture.value(9, 3), 28);

    SECTION("an edit recomputes the row and the rows that follow it")
    {
        fixture.setValue(3, 0, 5);
        const RecalcReport report = fixture.engine->recalc({fixture.key(3, 0)});
        INFO("rows: " << fixture.value(1, 3).toPlainString() << ' ' << fixture.value(2, 3).toPlainString() << ' '
                      << fixture.value(3, 3).toPlainString() << ' ' << fixture.value(4, 3).toPlainString() << ' '
                      << fixture.value(5, 3).toPlainString() << ' ' << fixture.value(9, 3).toPlainString());
        CHECK_NUM(fixture.value(2, 3), 30); // above the edit: untouched
        CHECK_NUM(fixture.value(3, 3), 35);
        CHECK_NUM(fixture.value(4, 3), 38);
        CHECK(report.evaluated == 7); // data rows 4 to 10
        CHECK(report.changedCells.size() == 7);
    }

    SECTION("a new data row in the middle is computed, and shifts the ones below")
    {
        const std::vector<EntityId> inserted = fixture.model.insertRows(fixture.tableId, 2, 1);
        REQUIRE(inserted.size() == 1);
        StructureChange change;
        change.insertedRows = inserted;
        fixture.engine->afterStructureChanged(fixture.tableId, change);
        const RecalcReport report = fixture.engine->recalc({});
        // Row 3 is new and blank: its balance is the one above it.
        CHECK_NUM(fixture.value(2, 3), 10);
        CHECK_NUM(fixture.value(3, 3), 30);
        CHECK_NUM(fixture.value(4, 3), 25);
        CHECK(contains(report.changedCells, CellKey{fixture.tableId, inserted.front(), fixture.table->colIdAt(3)}));
        // A value typed into the new row takes part.
        fixture.setValue(2, 0, 100);
        fixture.engine->recalc({fixture.key(2, 0)});
        CHECK_NUM(fixture.value(2, 3), 110);
        CHECK_NUM(fixture.value(3, 3), 130);
        CHECK_NUM(fixture.value(4, 3), 125);
    }

    SECTION("a row that moves takes its neighbours along")
    {
        // The last row with an amount (3) moves up under the first data row:
        // 3, 10, 20, -5.
        fixture.model.moveRows(fixture.tableId, 4, 1, 1);
        StructureChange change;
        change.rowsReordered = true;
        fixture.engine->afterStructureChanged(fixture.tableId, change);
        fixture.engine->recalc({});
        CHECK_NUM(fixture.value(1, 3), 3);
        CHECK_NUM(fixture.value(2, 3), 13);
        CHECK_NUM(fixture.value(3, 3), 33);
        CHECK_NUM(fixture.value(4, 3), 28);
    }

    SECTION("a removed row changes what the row above is")
    {
        fixture.model.removeRows(fixture.tableId, 2, 1); // the row holding 20
        StructureChange change;
        change.rowsRemoved = true;
        fixture.engine->afterStructureChanged(fixture.tableId, change);
        fixture.engine->recalc({});
        CHECK_NUM(fixture.value(1, 3), 10);
        CHECK_NUM(fixture.value(2, 3), 5);
        CHECK_NUM(fixture.value(3, 3), 8);
    }

    SECTION("the row below is read with a negative offset")
    {
        REQUIRE_FORMULA(fixture, 2, "A$-1 != null ? A$-1 - A : 0");
        CHECK_NUM(fixture.value(1, 2), 10); // 20 - 10
        CHECK_NUM(fixture.value(2, 2), -25); // -5 - 20
        CHECK_NUM(fixture.value(3, 2), 8); // 3 - (-5)
        CHECK_NUM(fixture.value(4, 2), 0); // the row below is blank
        CHECK_NUM(fixture.value(5, 2), 0); // both blank
        // Reading itself one row up and one row down closes a loop; one
        // direction alone is a chain, which is no cycle.
        CHECK(fixture.setFormula(2, "C$-1 + 1"));
        CHECK_NUM(fixture.value(1, 2), 9); // 9 rows of "+ 1", from the last one up
        CHECK(fixture.setFormula(2, "C$1 + C$-1"));
        CHECK_ERR(fixture.value(1, 2), ErrorCode::Cycle);
    }

    SECTION("the header row is no data row: an offset never reaches into it")
    {
        REQUIRE_FORMULA(fixture, 4, "A$1 == null ? \"首行\" : \"有上行\"");
        CHECK_TEXT(fixture.value(1, 4), "首行");
        CHECK_TEXT(fixture.value(2, 4), "有上行");
        CHECK(fixture.value(0, 4).isEmpty()); // the header row is not computed
    }
}

TEST_CASE("JavaScript errors become spreadsheet error codes", "[formula][engine]")
{
    FormulaFixture fixture;
    struct Sample {
        const char* source;
        ErrorCode code;
        bool accepted; // false when the source does not compile
    };
    constexpr Sample samples[]{
        {"1 / 0", ErrorCode::DivByZero, true},                        // Infinity
        {"0 / 0", ErrorCode::Value, true},                            // NaN
        {"null.foo", ErrorCode::Type, true},                          // TypeError
        {"noSuchFunction(3)", ErrorCode::Name, true},                 // ReferenceError
        {"throw new Error(\"boom\")", ErrorCode::RuntimeError, true}, // #JS_ERR!
        {"new Array(-1)", ErrorCode::Value, true},                    // RangeError
        {"(A1 +", ErrorCode::Syntax, false},                          // parse error
        {"A1 + 'abc", ErrorCode::Syntax, false},                      // lexical error
    };

    // Column C, away from the cells the sources mention.
    for (const auto& sample : samples) {
        INFO(sample.source);
        std::string error;
        const bool ok = fixture.engine->setColumnFormula(fixture.column(2), sample.source, &error);
        CHECK(ok == sample.accepted);
        if (!sample.accepted) {
            CHECK_FALSE(error.empty());
        }
        fixture.engine->recalc({});
        // Stored all the same: the data rows of the column show where it went wrong.
        CHECK(fixture.table->cols[2].isFormula());
        CHECK_ERR(fixture.value(1, 2), sample.code);
    }

    // A formula that does not parse can be fixed in place.
    fixture.setValue(2, 0, 4);
    REQUIRE_FORMULA(fixture, 2, "A2 * 10");
    CHECK_NUM(fixture.value(1, 2), 40);

    // Errors travel through the columns that read them.
    fixture.engine->setColumnFormula(fixture.column(1), "1 / 0", nullptr);
    fixture.engine->recalc({});
    REQUIRE_FORMULA(fixture, 2, "B1 + 100");
    CHECK_ERR(fixture.value(1, 2), ErrorCode::DivByZero);
}

TEST_CASE("Errors raised by the script carry their own code", "[formula][engine][builtins]")
{
    FormulaFixture fixture;
    const char* source = "if (A1 < 0) { throw new FormulaError(\"#VALUE!\", \"不能为负数\"); } return A1 * 2;";
    fixture.setValue(1, 0, 3);
    REQUIRE_FORMULA(fixture, 1, source);
    CHECK_NUM(fixture.value(1, 1), 6);

    fixture.setValue(1, 0, -3);
    fixture.engine->recalc({fixture.key(1, 0)});
    CHECK_ERR(fixture.value(1, 1), ErrorCode::Value);
    CHECK(fixture.value(1, 1).errorMessage() == "不能为负数");

    // An unknown code is still an error, reported as a script error.
    fixture.engine->setColumnFormula(fixture.column(2), "throw new FormulaError(\"#NOPE!\", \"x\")", nullptr);
    fixture.engine->recalc({});
    CHECK_ERR(fixture.value(1, 2), ErrorCode::RuntimeError);
}

TEST_CASE("References survive structural changes", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(2, 0, 30);
    // The formula names the cell A2 by its coordinates, from a column of its own.
    REQUIRE_FORMULA(fixture, 3, "A2 * 2");
    REQUIRE_NUM(fixture.value(5, 3), 60);

    auto& model = fixture.model;
    // Tell the engine what changed, and compute what it made stale.
    const auto after = [&fixture](const StructureChange& change) {
        fixture.engine->afterStructureChanged(fixture.tableId, change);
        return fixture.engine->recalc({});
    };

    SECTION("rows inserted above move the reference down")
    {
        StructureChange inserted;
        inserted.insertedRows = model.insertRows(fixture.tableId, 0, 2);
        after(inserted);
        CHECK(fixture.formulaText(3) == "A4 * 2");
        CHECK_NUM(fixture.value(7, 3), 60);

        model.removeRows(fixture.tableId, 0, 2);
        StructureChange removed;
        removed.rowsRemoved = true;
        after(removed);
        CHECK(fixture.formulaText(3) == "A2 * 2");
        CHECK_NUM(fixture.value(5, 3), 60);
    }

    SECTION("columns inserted before move the reference right")
    {
        model.insertColumns(fixture.tableId, 0, 1);
        StructureChange columns;
        columns.columnsChanged = true;
        after(columns);
        // The formula column moved with the others: it is column E now.
        CHECK(fixture.table->isFormulaColumn(4));
        CHECK(fixture.formulaText(4) == "B2 * 2");
        CHECK_NUM(fixture.value(5, 4), 60);
    }

    SECTION("moving a row keeps the reference on its cell")
    {
        // Onto the top, that is: under the header row, which never moves.
        model.moveRows(fixture.tableId, 2, 1, 0);
        StructureChange reordered;
        reordered.rowsReordered = true;
        after(reordered);
        CHECK(fixture.formulaText(3) == "A1 * 2");
        CHECK_NUM(fixture.value(5, 3), 60);
    }

    SECTION("deleting the referenced row leaves #REF!")
    {
        model.removeRows(fixture.tableId, 2, 1);
        StructureChange removed;
        removed.rowsRemoved = true;
        after(removed);
        CHECK_ERR(fixture.value(4, 3), ErrorCode::Ref);
        CHECK(fixture.formulaText(3) == "#REF! * 2");
    }

    SECTION("editing the cell that moved in recomputes the formula")
    {
        StructureChange inserted;
        inserted.insertedRows = model.insertRows(fixture.tableId, 0, 1);
        after(inserted);
        fixture.setValue(3, 0, 50);
        fixture.engine->recalc({fixture.key(3, 0)});
        CHECK_NUM(fixture.value(6, 3), 100);
    }

    SECTION("deleting the referenced column leaves #REF!, and a column added does not")
    {
        model.removeColumns(fixture.tableId, 0, 1);
        StructureChange columns;
        columns.columnsChanged = true;
        after(columns);
        CHECK_ERR(fixture.value(5, 2), ErrorCode::Ref);
        CHECK(fixture.formulaText(2) == "#REF! * 2");
    }
}

TEST_CASE("Rows that become data rows are computed; rows that stop being them are emptied", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setTitle(0, ""); // the header cell of column A is empty, like any new row
    for (int row = 1; row < 10; ++row) {
        fixture.setValue(row, 0, row);
    }
    REQUIRE_FORMULA(fixture, 2, "A * 2");
    // A reader that names one data row of the column by its coordinates.
    REQUIRE_FORMULA(fixture, 3, "C1 + 1");
    CHECK_NUM(fixture.value(5, 3), 3);
    const EntityId header = fixture.table->rowIdAt(0);

    const auto after = [&fixture](const StructureChange& change) {
        fixture.engine->afterStructureChanged(fixture.tableId, change);
        return fixture.engine->recalc({});
    };
    const auto columnC = [&fixture](int row) { return fixture.table->cell(fixture.table->rowIdAt(row), fixture.table->colIdAt(2)); };

    SECTION("rows inserted above the data go in under the header, which stays the header")
    {
        StructureChange inserted;
        inserted.insertedRows = fixture.model.insertRows(fixture.tableId, 0, 2);
        const RecalcReport report = after(inserted);
        // The two new rows are data rows, uncomputed so far — in each of the
        // two formula columns.
        CHECK(report.evaluated == 4);
        CHECK(fixture.table->rowPos(header) == 0);
        CHECK(fixture.table->isHeaderRow(header));
        CHECK_FALSE(fixture.table->isComputed(0, 2));
        CHECK_NUM(fixture.value(1, 2), 0); // empty * 2
        CHECK_NUM(fixture.value(2, 2), 0);
        CHECK_NUM(fixture.value(3, 2), 2); // the row that held 1
        CHECK_NUM(fixture.value(4, 2), 4);
        CHECK_NUM(fixture.value(11, 2), 18);
        // The reader's cell moved down with its row.
        CHECK(fixture.formulaText(3) == "C3 + 1");
        CHECK_NUM(fixture.value(7, 3), 3);

        // Removing rows at the top starts under the header: it stays, the
        // rows below close the gap, and the reader follows its cell back.
        fixture.model.removeRows(fixture.tableId, 0, 2);
        StructureChange removed;
        removed.rowsRemoved = true;
        after(removed);
        CHECK(fixture.table->rowCount() == 10);
        CHECK(fixture.table->rowIdAt(0) == header);
        CHECK(fixture.formulaText(3) == "C1 + 1");
        CHECK_NUM(fixture.value(1, 2), 2);
        CHECK_NUM(fixture.value(5, 3), 3);
    }

    SECTION("the header row is never a data row, whatever its cells hold")
    {
        fixture.table->cellOrCreate(header, fixture.table->colIdAt(0)).value = CellValue::number(41);
        after(StructureChange{});
        CHECK(fixture.table->columnTitle(0) == "41");
        CHECK_FALSE(fixture.table->isComputed(0, 2));
        CHECK_FALSE(fixture.table->isComputed(0, 3));
        // The header cells of the two formula columns are their titles still.
        CHECK(fixture.value(0, 2).text() == "金额");
        CHECK(fixture.value(0, 3).text() == "余额");
        CHECK_NUM(fixture.value(1, 2), 2); // the data rows are untouched
        CHECK_NUM(fixture.value(1, 3), 3);
    }

    SECTION("a footer that grows does the same at the other end")
    {
        fixture.table->options.footerRows = 2;
        StructureChange options;
        options.optionsChanged = true;
        after(options);
        CHECK(columnC(8) == nullptr);
        CHECK(columnC(9) == nullptr);
        CHECK_NUM(fixture.value(7, 2), 14);
        fixture.table->options.footerRows = 0;
        after(options);
        CHECK_NUM(fixture.value(8, 2), 16);
        CHECK_NUM(fixture.value(9, 2), 18);
    }

    SECTION("removing rows at the top starts under the header")
    {
        fixture.model.removeRows(fixture.tableId, 0, 1);
        StructureChange removed;
        removed.rowsRemoved = true;
        after(removed);
        CHECK(fixture.table->rowCount() == 9);
        CHECK(fixture.table->rowIdAt(0) == header);
        CHECK_FALSE(fixture.table->isComputed(0, 2));
        CHECK(fixture.value(0, 2).text() == "金额"); // the title, not a computed value
        CHECK_NUM(fixture.value(1, 2), 4); // the row that held 2, now the first data row
        CHECK_ERR(fixture.value(1, 3), ErrorCode::Ref); // its reader names the row that is gone
    }
}

TEST_CASE("A relative column follows its column, and is shown by its current title", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(1, 0, 7);
    fixture.setValue(1, 1, 5);
    REQUIRE_FORMULA(fixture, 3, "数量 * 单价");
    CHECK_NUM(fixture.value(1, 3), 35);

    // The title changed: the formula still reads the same column, and says so.
    fixture.setTitle(0, "件数");
    fixture.engine->refreshSources();
    CHECK(fixture.formulaText(3) == "件数 * 单价");
    CHECK_NUM(fixture.value(1, 3), 35);

    // Columns move: the formula goes with the one it reads — by its title,
    // and by its letter when the column it reads has none.
    REQUIRE_FORMULA(fixture, 4, "A * 2");
    const EntityId quantity = fixture.table->colIdAt(0);
    fixture.model.moveColumns(fixture.tableId, 0, 1, 3);
    REQUIRE(fixture.table->colPos(quantity) == 2); // B, C, A, D, E, F
    StructureChange columns;
    columns.columnsChanged = true;
    fixture.engine->afterStructureChanged(fixture.tableId, columns);
    fixture.engine->refreshSources();
    fixture.engine->recalc({});
    CHECK(fixture.table->isFormulaColumn(3));
    CHECK(fixture.formulaText(3) == "件数 * 单价");
    CHECK(fixture.formulaText(4) == "C * 2");
    CHECK_NUM(fixture.value(1, 3), 35);
    CHECK_NUM(fixture.value(1, 4), 14);
}

TEST_CASE("The header row is row 0: formulas read its cells, and never write them", "[formula][engine]")
{
    FormulaFixture fixture;
    // A0 is the title of column A, in every row of the column that reads it.
    REQUIRE_FORMULA(fixture, 2, "A0");
    CHECK_TEXT(fixture.value(1, 2), "数量");
    CHECK_TEXT(fixture.value(9, 2), "数量");
    CHECK(fixture.formulaText(2) == "A0");

    // The title changed: so did the column that reads it.
    fixture.setTitle(0, "件数");
    const RecalcReport report = fixture.engine->recalc({fixture.key(0, 0)});
    CHECK_TEXT(fixture.value(1, 2), "件数");
    CHECK_TEXT(fixture.value(9, 2), "件数");
    CHECK(report.changedCells.size() == 9);
    CHECK(fixture.formulaText(2) == "A0"); // the coordinates did not change with the text

    // A header cell may hold a number: it is a value like any other to a
    // formula, and the formula of a column does not touch the header cell
    // of its own column.
    fixture.table->cellOrCreate(fixture.table->rowIdAt(0), fixture.table->colIdAt(0)).value = CellValue::number(3);
    fixture.setValue(1, 0, 4);
    REQUIRE_FORMULA(fixture, 3, "A0 + A1");
    CHECK_NUM(fixture.value(1, 3), 7);
    CHECK_NUM(fixture.value(9, 3), 7);
    CHECK(fixture.table->columnTitle(0) == "3");
    CHECK_TEXT(fixture.value(0, 3), "余额"); // the header cell of the formula column: its title

    // Editing the header cell is an edit like any other.
    fixture.setValue(0, 0, 10);
    fixture.engine->recalc({fixture.key(0, 0)});
    CHECK_NUM(fixture.value(1, 3), 14);
}

TEST_CASE("A title that names two columns has to be spelled by its letter", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(1, 0, 7);
    fixture.setValue(1, 5, 9);
    fixture.setTitle(5, "数量");
    CHECK_FALSE(fixture.setFormula(2, "数量 * 2"));
    CHECK(fixture.lastError.find("不唯一") != std::string::npos);
    REQUIRE_FORMULA(fixture, 2, "A * 2");
    REQUIRE_FORMULA(fixture, 3, "F * 2");
    CHECK_NUM(fixture.value(1, 2), 14);
    CHECK_NUM(fixture.value(1, 3), 18);
}

TEST_CASE("Ranges grow with the table and follow renames", "[formula][engine][builtins]")
{
    FormulaFixture fixture;
    fixture.setValue(1, 0, 1);
    fixture.setValue(2, 0, 2);
    fixture.setValue(3, 0, 3);
    REQUIRE_FORMULA(fixture, 3, "SUM(A1:A3)");
    CHECK_NUM(fixture.value(1, 3), 6);

    // A row inside the area belongs to it from now on.
    const std::vector<EntityId> inserted = fixture.model.insertRows(fixture.tableId, 2, 1);
    StructureChange change;
    change.insertedRows = inserted;
    fixture.engine->afterStructureChanged(fixture.tableId, change);
    fixture.engine->recalc({});
    CHECK(fixture.formulaText(3) == "SUM(A1:A4)");
    fixture.setValue(2, 0, 10);
    fixture.engine->recalc({fixture.key(2, 0)});
    CHECK_NUM(fixture.value(1, 3), 16);

    // A whole column skips the header band but includes every body row. The
    // formula names another table: its own column would read itself.
    Table& income = fixture.model.addTable(fixture.sheetId, "收入", 0.0, 300.0, 8, 2);
    income.options.footerRows = 1;
    for (int row = 1; row < 7; ++row) {
        cellAt(fixture, income, row, 0).value = CellValue::number(5);
    }
    cellAt(fixture, income, 0, 0).value = CellValue::number(1000);
    cellAt(fixture, income, 7, 0).value = CellValue::number(2000);
    REQUIRE_FORMULA(fixture, 4, "SUM(收入::A:A)");
    CHECK_NUM(fixture.value(1, 4), 30);
    // ALL() also reads the bands.
    REQUIRE_FORMULA(fixture, 5, "SUM(ALL(收入::A:A))");
    CHECK_NUM(fixture.value(1, 5), 3030);

    // Renaming the table rewrites what the user sees; the ids did not change.
    REQUIRE(fixture.model.renameObject(income.id(), "2026 收入"));
    fixture.engine->refreshSources();
    CHECK(fixture.formulaText(4) == "SUM('2026 收入'::A:A)");
    CHECK_NUM(fixture.value(1, 4), 30);
    REQUIRE_FORMULA(fixture, 5, "'2026 收入'::A1 * 2");
    CHECK_NUM(fixture.value(1, 5), 10);
    REQUIRE(fixture.model.renameObject(income.id(), "利润"));
    fixture.engine->refreshSources();
    CHECK(fixture.formulaText(4) == "SUM(利润::A:A)");
    CHECK(fixture.formulaText(5) == "利润::A1 * 2");
    CHECK_NUM(fixture.value(1, 5), 10);
}

TEST_CASE("Removing a table turns its readers into #REF!", "[formula][engine]")
{
    FormulaFixture fixture;
    Table& other = fixture.model.addTable(fixture.sheetId, "其它", 0.0, 500.0, 4, 3);
    cellAt(fixture, other, 1, 0).value = CellValue::number(21);
    REQUIRE_FORMULA(fixture, 1, "其它::A1 * 2");
    CHECK_NUM(fixture.value(1, 1), 42);

    const EntityId otherId = other.id();
    REQUIRE(fixture.model.removeObject(otherId));
    fixture.engine->afterGridRemoved(otherId);
    const RecalcReport report = fixture.engine->recalc({});
    CHECK_ERR(fixture.value(1, 1), ErrorCode::Ref);
    CHECK(report.changedCells.size() == 9);
    CHECK(fixture.formulaText(1) == "#REF! * 2");
    // The removed table's own formulas are simply gone.
    fixture.engine->recalcAll();
    CHECK_ERR(fixture.value(1, 1), ErrorCode::Ref);
}

TEST_CASE("Cycles are reported and heal when broken", "[formula][engine]")
{
    FormulaFixture fixture;
    REQUIRE(fixture.setFormula(0, "B + 1"));
    REQUIRE(fixture.setFormula(1, "A + 1"));
    REQUIRE(fixture.setFormula(2, "B + 1")); // depends on the cycle
    REQUIRE(fixture.setFormula(3, "D + 1")); // reads itself
    const RecalcReport report = fixture.engine->recalcAll();
    CHECK_ERR(fixture.value(1, 0), ErrorCode::Cycle);
    CHECK_ERR(fixture.value(1, 1), ErrorCode::Cycle);
    CHECK_ERR(fixture.value(1, 2), ErrorCode::Cycle);
    CHECK_ERR(fixture.value(1, 3), ErrorCode::Cycle);
    CHECK(report.cycles.size() == 36); // four columns, nine data rows

    // Column B becomes a constant: the rest settles.
    fixture.clearFormula(1);
    std::vector<CellKey> constants;
    for (int row = 1; row < 10; ++row) {
        fixture.setValue(row, 1, 41);
        constants.push_back(fixture.key(row, 1));
    }
    const RecalcReport healed = fixture.engine->recalc(constants);
    CHECK_NUM(fixture.value(1, 0), 42);
    CHECK_NUM(fixture.value(1, 2), 42);
    CHECK_ERR(fixture.value(1, 3), ErrorCode::Cycle);
    // Column D does not read B, so this run never came near it.
    CHECK(healed.cycles.empty());
}

TEST_CASE("Formulas can be replaced, cleared and reloaded", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(1, 0, 6);
    REQUIRE_FORMULA(fixture, 2, "A1 * 2");
    REQUIRE_FORMULA(fixture, 3, "C1 + 1");
    CHECK_NUM(fixture.value(1, 3), 13);

    // What the column held is no data: setting the formula replaced it.
    fixture.setValue(1, 2, 100); // a formula column takes no value
    fixture.engine->recalc({fixture.key(1, 2)});
    CHECK_NUM(fixture.value(1, 2), 12);

    // The column's formula is cleared: a data column again, without values.
    fixture.clearFormula(2);
    CHECK_FALSE(fixture.table->isFormulaColumn(2));
    CHECK(fixture.value(1, 2).isEmpty());
    CHECK_NUM(fixture.value(1, 3), 1); // what it reads is blank: null + 1
    fixture.setValue(1, 2, 100);
    fixture.engine->recalc({fixture.key(1, 2)});
    CHECK_NUM(fixture.value(1, 3), 101);
    fixture.setValue(1, 0, 7);
    const RecalcReport detached = fixture.engine->recalc({fixture.key(1, 0)});
    CHECK_NUM(fixture.value(1, 2), 100);
    CHECK(detached.evaluated == 0);

    // Undo brings the formula back, with its dependencies.
    REQUIRE(fixture.setFormula(2, "A1 * 2"));
    CHECK_NUM(fixture.value(1, 2), 14);
    CHECK_NUM(fixture.value(1, 3), 15);

    // Loading the file: the graph is rebuilt from the stored references.
    fixture.engine->rebuildAll();
    fixture.setValue(1, 0, 9);
    const RecalcReport all = fixture.engine->recalcAll();
    CHECK(all.evaluated == 18); // two columns, nine data rows
    CHECK_NUM(fixture.value(1, 2), 18);
    CHECK_NUM(fixture.value(1, 3), 19);
}

TEST_CASE("Custom function modules extend the formula language", "[formula][engine]")
{
    FormulaFixture fixture;
    CustomFunction helpers;
    helpers.name = "helpers";
    helpers.code = "export function double(x) { return x * 2; }\n";
    CustomFunction main;
    main.name = "finance_utils";
    main.code = "import { double } from \"./helpers.js\";\n"
                "export function calcTax(taxable) { return double(taxable) * 0.1; }\n"
                "export const rate = 0.1;\n";
    fixture.model.setCustomFunctions({helpers, main});
    const std::vector<std::string> loaded = fixture.engine->loadCustomFunctions();
    INFO("load errors: " << joinLines(loaded));
    REQUIRE(loaded.empty());
    REQUIRE(fixture.engine->customFunctionNames().size() == 2);

    fixture.setValue(1, 0, 500);
    REQUIRE_FORMULA(fixture, 1, "calcTax(A1) * 2");
    REQUIRE_FORMULA(fixture, 2, "finance_utils.calcTax(A1)");
    REQUIRE_FORMULA(fixture, 3, "double(A1)");
    // calcTax(500) = double(500) * 0.1 = 100.
    CHECK_NUM(fixture.value(1, 1), 200);
    CHECK_NUM(fixture.value(1, 2), 100);
    CHECK_NUM(fixture.value(1, 3), 1000);

    // Only functions are published; a plain const stays inside its module.
    REQUIRE(fixture.setFormula(4, "rate"));
    CHECK_ERR(fixture.value(1, 4), ErrorCode::Name);

    // Editing a module recomputes exactly the columns that call it.
    main.code = "import { double } from \"./helpers.js\";\nexport function calcTax(taxable) { return double(taxable) * 0.2; }\n";
    fixture.model.setCustomFunctions({helpers, main});
    const std::vector<std::string> reloaded = fixture.engine->loadCustomFunctions();
    INFO("reload errors: " << joinLines(reloaded));
    REQUIRE(reloaded.empty());
    fixture.engine->afterCustomFunctionChanged("calcTax");
    const RecalcReport report = fixture.engine->recalc({});
    CHECK_NUM(fixture.value(1, 1), 400);
    CHECK_NUM(fixture.value(1, 2), 200);
    CHECK_NUM(fixture.value(1, 3), 1000);
    CHECK(report.evaluated == 18);
    CHECK(report.changedCells.size() == 18);
    CHECK(fixture.engine->dependentsOfCustomFunction("double").size() == 1);

    // A function that disappears leaves #NAME! behind.
    fixture.model.setCustomFunctions({helpers});
    REQUIRE(fixture.engine->loadCustomFunctions().empty());
    fixture.engine->afterCustomFunctionChanged("calcTax");
    const RecalcReport gone = fixture.engine->recalc({});
    CHECK(gone.evaluated == 18);
    CHECK_ERR(fixture.value(1, 1), ErrorCode::Name);
    CHECK_ERR(fixture.value(1, 2), ErrorCode::Name);

    // Disabled modules are not loaded at all.
    CustomFunction disabled = helpers;
    disabled.enabled = false;
    fixture.model.setCustomFunctions({disabled});
    REQUIRE(fixture.engine->loadCustomFunctions().empty());
    CHECK(fixture.engine->customFunctionNames().empty());

    // A broken module is reported, not thrown.
    CustomFunction broken;
    broken.name = "broken";
    broken.code = "export function f( {";
    fixture.model.setCustomFunctions({broken});
    const std::vector<std::string> errors = fixture.engine->loadCustomFunctions();
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].rfind("broken:", 0) == 0);
}

TEST_CASE("Custom functions may not shadow the built-ins", "[formula][engine][builtins]")
{
    FormulaFixture fixture;
    CustomFunction clash;
    clash.name = "clash";
    clash.code = "export function SUM(a, b) { return a + b; }\nexport function ok(x) { return x; }\n";
    fixture.model.setCustomFunctions({clash});
    const std::vector<std::string> errors = fixture.engine->loadCustomFunctions();
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].find("SUM") != std::string::npos);
    // The module's other exports still work.
    REQUIRE_FORMULA(fixture, 0, "ok(4) + SUM(1, 2)");
    CHECK_NUM(fixture.value(1, 0), 7);
}

TEST_CASE("Runaway scripts are stopped without taking the engine down", "[formula][engine]")
{
    SECTION("the time limit")
    {
        EngineSettings settings;
        settings.jsTimeoutMs = 80;
        FormulaFixture fixture{settings};
        fixture.engine->setColumnFormula(fixture.column(0), "while (true) {}", nullptr);
        const RecalcReport report = fixture.engine->recalc({});
        CHECK_ERR(fixture.value(1, 0), ErrorCode::Timeout);
        CHECK(report.elapsedMs < 9000.0);
        REQUIRE_FORMULA(fixture, 1, "1 + 1");
        CHECK_NUM(fixture.value(1, 1), 2);
    }

    SECTION("the memory limit")
    {
        EngineSettings settings;
        settings.jsTimeoutMs = 10000;
        settings.memoryLimitBytes = std::size_t{4} << 20;
        FormulaFixture fixture{settings};
        fixture.engine->setColumnFormula(fixture.column(0), "let a = []; while (true) { a.push(new Array(20000).fill(1)); }", nullptr);
        fixture.engine->recalc({});
        CHECK_ERR(fixture.value(1, 0), ErrorCode::OutOfMemory);
        REQUIRE_FORMULA(fixture, 1, "[1, 2, 3]");
        CHECK(fixture.value(1, 1).text() == "[1,2,3]");
    }

    SECTION("endless recursion")
    {
        EngineSettings settings;
        settings.jsTimeoutMs = 5000;
        FormulaFixture fixture{settings};
        fixture.engine->setColumnFormula(fixture.column(0), "function f() { return f(); } f()", nullptr);
        const RecalcReport report = fixture.engine->recalc({});
        CHECK(fixture.value(1, 0).isError());
        CHECK_FALSE(isError(fixture.value(1, 0), ErrorCode::Timeout));
        CHECK(report.elapsedMs < 27000.0);
        REQUIRE_FORMULA(fixture, 1, "1 + 1");
        CHECK_NUM(fixture.value(1, 1), 2);
    }

    SECTION("the caller cancels between rows")
    {
        FormulaFixture fixture;
        REQUIRE_FORMULA(fixture, 1, "A * 2");
        REQUIRE_FORMULA(fixture, 2, "B * 2");
        int polls = 0;
        const RecalcReport report = fixture.engine->recalc({fixture.key(1, 0)}, [&polls] { return ++polls > 1; });
        CHECK(report.cancelled);
        CHECK(report.evaluated == 0);
        REQUIRE(report.pending.size() == 2);
        CHECK(contains(report.pending, fixture.key(1, 1)));
        CHECK(contains(report.pending, fixture.key(1, 2)));
        // The next run without cancellation finishes the work.
        const RecalcReport finished = fixture.engine->recalcAll();
        CHECK(finished.evaluated == 18);
        CHECK_NUM(fixture.value(1, 2), 0);
    }
}

TEST_CASE("Query tables refresh and feed formulas", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(1, 0, 3);
    fixture.setValue(2, 0, 4);
    auto query = std::make_unique<QueryTable>(fixture.model.allocId(), fixture.sheetId, "汇总");
    const EntityId queryId = query->id();
    fixture.model.addObject(std::move(query));
    SumRunner runner;
    runner.source = fixture.table;
    fixture.engine->setQueryRunner(&runner);
    fixture.engine->setQueryTable(queryId, {});
    const QueryTable* table = fixture.model.queryTableById(queryId);
    REQUIRE(table != nullptr);

    SECTION("results arrive, update and stay quiet when unchanged")
    {
        REQUIRE_FORMULA(fixture, 4, "汇总::A1 * 10");
        CHECK_ERR(fixture.value(1, 4), ErrorCode::Ref); // no row before the first run
        const RecalcReport first = fixture.engine->recalcAll();
        CHECK(first.refreshed == 1);
        CHECK(first.changedQueryTables.size() == 1);
        CHECK(first.changedQueryTables[0] == queryId);
        CHECK_NUM(fixture.value(1, 4), 70);

        fixture.setValue(2, 0, 6);
        const RecalcReport second = fixture.engine->recalc({fixture.key(2, 0)});
        CHECK(second.refreshed == 1);
        CHECK_NUM(fixture.value(1, 4), 90);

        // An edit outside the query's sources does not run it again.
        fixture.setValue(5, 5, 1);
        const RecalcReport aside = fixture.engine->recalc({fixture.key(5, 5)});
        CHECK(aside.refreshed == 0);

        const RecalcReport again = fixture.engine->recalcAll();
        CHECK(again.refreshed == 1);
        CHECK(again.changedQueryTables.empty());
        CHECK(runner.runs == 3);
    }

    SECTION("a failing query shows its message and recovers")
    {
        runner.fail = true;
        const RecalcReport failed = fixture.engine->recalcAll();
        CHECK(failed.changedQueryTables.size() == 1);
        CHECK(table->lastError == "near \"SELEC\": syntax error");
        CHECK(table->result.empty());

        runner.fail = false;
        const RecalcReport recovered = fixture.engine->recalcAll();
        CHECK(table->lastError.empty());
        REQUIRE(table->result.rows.size() == 1);
        CHECK_NUM(table->result.rows[0][0], 7);
        CHECK(recovered.changedQueryTables.size() == 1);
    }

    SECTION("a query that reads its own reader is an SQL cycle")
    {
        // The query sums column A, so a formula in column A closes a loop.
        REQUIRE_FORMULA(fixture, 0, "汇总::A1 * 10");
        INFO("query error: " << table->lastError);
        const RecalcReport report = fixture.engine->recalcAll();
        CHECK(table->lastError == "#SQL_CYCLE!");
        CHECK_ERR(fixture.value(1, 0), ErrorCode::Cycle);
        CHECK(contains(report.cycles, queryTableNodeKey(queryId)));
        CHECK(contains(report.cycles, fixture.key(1, 0)));
        CHECK(report.changedQueryTables.size() == 1);

        // Taking the formula away opens the loop.
        fixture.clearFormula(0);
        fixture.setValue(1, 0, 5);
        fixture.setValue(2, 0, 4);
        const RecalcReport healed = fixture.engine->recalc({fixture.key(1, 0), fixture.key(2, 0)});
        CHECK(table->lastError.empty());
        REQUIRE(table->result.rows.size() == 1);
        CHECK_NUM(table->result.rows[0][0], 9);
        CHECK(healed.cycles.empty());
    }

    SECTION("without a runner the query simply waits")
    {
        fixture.engine->setQueryRunner(nullptr);
        const RecalcReport report = fixture.engine->recalcAll();
        CHECK(report.refreshed == 0);
        CHECK(table->result.empty());
    }
}

TEST_CASE("The editor can compile and preview a column formula without storing it", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(1, 0, 3);
    fixture.setValue(1, 1, 4);
    // The formula of column C, previewed for the first data row.
    const Location where{fixture.tableId, 1, 2};

    const CompileResult compiled = fixture.engine->compile(where, "A1 + 收入::B1  /* x */ + B1");
    INFO(compiled.error);
    REQUIRE(compiled.ok);
    REQUIRE(compiled.sourceSpans.size() == 3);
    CHECK(compiled.sourceSpans[0].start == 0);
    CHECK(compiled.sourceSpans[0].length == 2); // A1
    CHECK(compiled.sourceSpans[1].length == std::string_view("收入::B1").size());
    CHECK(compiled.sourceSpans[1].start == 5);
    CHECK(compiled.sourceSpans[2].start == std::string_view("A1 + 收入::B1  /* x */ + ").size());
    CHECK(compiled.sourceSpans[2].length == 2); // B1
    CHECK(compiled.sourceSpans[0].slot == 0);
    CHECK(compiled.sourceSpans[1].slot == 1);
    CHECK(compiled.sourceSpans[2].slot == 2);

    // Nothing is written: C1 stays as it was after a preview.
    const CellValue before = fixture.value(1, 2);
    std::string error;
    const auto value = fixture.engine->preview(where, "A1 + B1", &error);
    REQUIRE(value.has_value());
    CHECK(isNumber(*value, 7));
    CHECK(error.empty());
    CHECK(fixture.value(1, 2) == before);
    CHECK_FALSE(fixture.table->isFormulaColumn(2));
    CHECK(fixture.engine->recalcAll().evaluated == 0);

    // A column's formula reads its own table relative to the previewed row.
    CHECK(isNumber(*fixture.engine->preview(where, "数量 * 单价", &error), 12));
    fixture.setValue(2, 0, 2);
    fixture.setValue(2, 1, 5);
    CHECK(isNumber(*fixture.engine->preview(Location{fixture.tableId, 2, 2}, "数量 * 单价", &error), 10));
    // Without a data row (a band row) the first one serves.
    CHECK(isNumber(*fixture.engine->preview(Location{fixture.tableId, 0, 2}, "A1 + B1", &error), 7));

    const auto broken = fixture.engine->preview(where, "(A1 +", &error);
    CHECK_FALSE(broken.has_value());
    CHECK_FALSE(error.empty());
    const auto failing = fixture.engine->preview(where, "1 / 0", &error);
    CHECK_FALSE(failing.has_value());
    CHECK(error.rfind("#DIV/0!", 0) == 0);

    // ALL(B:B) is one reference, as long as it reads.
    const CompileResult all = fixture.engine->compile(where, "ALL(B:B) + 1");
    REQUIRE(all.ok);
    REQUIRE(all.sourceSpans.size() == 1);
    CHECK(all.sourceSpans[0].length == std::string_view("ALL(B:B)").size());

    // What the row offsets of a formula read for a data row: what the editor
    // shows next to "余额$1".
    const CompileResult running = fixture.engine->compile(where, "(余额$1 ?? 0) + 数量");
    REQUIRE(running.ok);
    auto offsets = fixture.engine->offsetValues(where, running.ir);
    REQUIRE(offsets.size() == 1);
    CHECK(offsets[0].first == 0);
    CHECK(offsets[0].second.isEmpty()); // nothing above the first data row
    fixture.setValue(1, 3, 100);
    fixture.setValue(1, 0, 7);
    offsets = fixture.engine->offsetValues(Location{fixture.tableId, 2, 2}, running.ir);
    REQUIRE(offsets.size() == 1);
    CHECK(isNumber(offsets[0].second, 100));
}

TEST_CASE("Free expressions evaluate without a document", "[formula][engine]")
{
    FormulaFixture fixture;
    std::string error;
    const auto one = fixture.engine->evaluateExpression("1 + 2 * 3", &error);
    REQUIRE(one.has_value());
    CHECK_NUM(*one, 7);
    CHECK(error.empty());

    const auto list = fixture.engine->evaluateExpression("[1, 2].map(x => x * 2)", &error);
    REQUIRE(list.has_value());
    CHECK(list->text() == "[2,4]");

    // Nothing stands behind a reference here.
    CHECK_FALSE(fixture.engine->evaluateExpression("A1 + 1", &error).has_value());
    CHECK_FALSE(error.empty());
    error.clear();
    CHECK_FALSE(fixture.engine->evaluateExpression("((1 + 2", &error).has_value());
    CHECK_FALSE(error.empty());
    error.clear();
    CHECK_FALSE(fixture.engine->evaluateExpression("1 + 'abc", &error).has_value());
    CHECK_FALSE(error.empty());
}

TEST_CASE("A free expression reads the tables it names", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(1, 0, 2);
    fixture.setValue(2, 0, 3);
    std::string error;

    // Qualified by the table's name it resolves against the document.
    const auto sum = fixture.engine->evaluateExpression("SUM(数据::A1:A2) * 2", &error);
    REQUIRE(sum.has_value());
    CHECK_NUM(*sum, 10);
    CHECK(error.empty());
    const auto method = fixture.engine->evaluateExpression("数据::A1:A2.sum()", &error);
    REQUIRE(method.has_value());
    CHECK_NUM(*method, 5);
    const auto builtins = fixture.engine->evaluateExpression("CONCAT(数据::A1, \"!\")", &error);
    REQUIRE(builtins.has_value());
    CHECK(builtins->text() == "2!");
    // A whole column of a named table, body rows only.
    const auto column = fixture.engine->evaluateExpression("SUM(数据::A:A)", &error);
    REQUIRE(column.has_value());
    CHECK_NUM(*column, 5);

    // Unqualified, or naming a table that does not exist: nothing to read.
    CHECK_FALSE(fixture.engine->evaluateExpression("A1 + 1", &error).has_value());
    CHECK_FALSE(error.empty());
    CHECK_FALSE(fixture.engine->evaluateExpression("SUM(不存在::A1:A2)", &error).has_value());
    CHECK_FALSE(error.empty());
}

TEST_CASE("The built-in library is available to formulas", "[formula][engine][builtins]")
{
    FormulaFixture fixture;

    SECTION("aggregation skips text and blanks, and propagates errors")
    {
        fixture.setValue(1, 0, 1);
        fixture.setValue(2, 0, 2);
        fixture.setText(3, 0, "三");
        fixture.setValue(4, 0, 4);
        REQUIRE_FORMULA(fixture, 1, "SUM(A1:A5)");
        REQUIRE_FORMULA(fixture, 2, "AVG(A1:A4)");
        REQUIRE_FORMULA(fixture, 3, "COUNT(A1:A5)");
        REQUIRE_FORMULA(fixture, 4, "A1:A5.filter(v => v > 1).sum()");
        CHECK_NUM(fixture.value(1, 1), 7);
        CHECK_NEAR(fixture.value(1, 2), 7.0 / 3.0);
        CHECK_NUM(fixture.value(1, 3), 3);
        CHECK_NUM(fixture.value(1, 4), 6);
        // Relative to every data row: the last one sums nothing but numbers too.
        CHECK_NUM(fixture.value(9, 1), 7);

        // An error lands in A5: every aggregation over the area shows it; AVG(A1:A4),
        // which does not reach A5, is not affected.
        cellAt(fixture, *fixture.table, 5, 0).value = CellValue::error(ErrorCode::DivByZero, "division by zero");
        const RecalcReport report = fixture.engine->recalc({fixture.key(5, 0)});
        REQUIRE(report.changedCells.size() == 27); // three columns, nine data rows
        CHECK_ERR(fixture.value(1, 1), ErrorCode::DivByZero);
        CHECK_ERR(fixture.value(1, 3), ErrorCode::DivByZero);
        CHECK_ERR(fixture.value(1, 4), ErrorCode::DivByZero);
        CHECK_NEAR(fixture.value(1, 2), 7.0 / 3.0);
    }

    SECTION("IFERROR catches what its first argument throws")
    {
        fixture.setValue(1, 0, 4);
        REQUIRE_FORMULA(fixture, 1, "IFERROR(A1 / A2, \"除数为空\")");
        REQUIRE_FORMULA(fixture, 2, "ISERROR(A1 / A2)");
        REQUIRE_FORMULA(fixture, 3, "IFERROR(SUM(A1:A2), -1)");
        CHECK_TEXT(fixture.value(1, 1), "除数为空");
        CHECK(fixture.value(1, 2).boolean());
        CHECK_NUM(fixture.value(1, 3), 4);

        fixture.setValue(2, 0, 2);
        fixture.engine->recalc({fixture.key(2, 0)});
        CHECK_NUM(fixture.value(1, 1), 2);
        CHECK_FALSE(fixture.value(1, 2).boolean());
    }

    SECTION("errors caught in JavaScript keep their code")
    {
        cellAt(fixture, *fixture.table, 1, 0).value = CellValue::error(ErrorCode::DivByZero, "division by zero");
        REQUIRE(fixture.setFormula(1, "try { A1 + 1; return \"ok\"; } catch (e) { return e.code; }"));
        CHECK_TEXT(fixture.value(1, 1), "#DIV/0!");
    }

    SECTION("lookup and reference helpers see the range's shape")
    {
        fixture.setValue(1, 0, 10);
        fixture.setValue(2, 0, 20);
        fixture.setValue(3, 0, 30);
        REQUIRE_FORMULA(fixture, 3, "ROWS(A1:A3) * 10 + COLS(A1:B2)");
        REQUIRE_FORMULA(fixture, 2, "ROW() * 100 + COL()");
        REQUIRE_FORMULA(fixture, 4, "INDEX(A1:A3, 2)");
        CHECK_NUM(fixture.value(1, 3), 32);
        // Row 2, the third column.
        CHECK_NUM(fixture.value(1, 2), 203);
        CHECK_NUM(fixture.value(2, 2), 303);
        CHECK_NUM(fixture.value(1, 4), 20);
    }

    SECTION("volatile formulas are recomputed by a full recalculation")
    {
        REQUIRE_FORMULA(fixture, 0, "RAND()");
        const double first = fixture.value(1, 0).number();
        CHECK(first >= 0.0);
        CHECK(first < 1.0);
        const RecalcReport report = fixture.engine->recalc({fixture.key(5, 5)});
        CHECK(report.evaluated == 0);
        const RecalcReport all = fixture.engine->recalcAll();
        CHECK(all.evaluated == 9);
        CHECK(fixture.value(1, 0).number() != first);
    }

    SECTION("completion offers functions, not plumbing")
    {
        const std::vector<std::string> names = fixture.engine->callableNames();
        CHECK(contains(names, "SUM"));
        CHECK(contains(names, "IFERROR"));
        CHECK(contains(names, "VLOOKUP"));
        CHECK(std::find(names.begin(), names.end(), "RangeView") == names.end());
        CHECK(std::find(names.begin(), names.end(), "FormulaError") == names.end());
        for (const std::string& name : names) {
            CHECK(name.rfind("__", 0) != 0);
        }
    }
}
