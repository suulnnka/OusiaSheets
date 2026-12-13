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
#define REQUIRE_FORMULA(fixture, row, col, source) \
    do { \
        const bool accepted = (fixture).setFormula((row), (col), (source)); \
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
#define REQUIRE_ERR(cell, expected) \
    do { \
        INFO("cell holds: " << (cell).toPlainString()); \
        REQUIRE(isError((cell), (expected))); \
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

TEST_CASE("Formulas compute from the cells they read", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(0, 0, 3);
    fixture.setValue(1, 0, 4);

    REQUIRE_FORMULA(fixture, 2, 0, "A1 + A2");
    CHECK_NUM(fixture.value(2, 0), 7);
    CHECK(fixture.formulaText(2, 0) == "A1 + A2");

    // Editing an input recomputes the formula and reports it.
    fixture.setValue(0, 0, 10);
    const RecalcReport report = fixture.engine->recalc({fixture.key(0, 0)});
    CHECK_NUM(fixture.value(2, 0), 14);
    REQUIRE(report.changedCells.size() == 1);
    CHECK(report.changedCells[0] == fixture.key(2, 0));
    CHECK(report.evaluated == 1);
    CHECK(report.cycles.empty());

    // An edit that does not reach the formula leaves it alone.
    const RecalcReport untouched = fixture.engine->recalc({fixture.key(5, 5)});
    CHECK(untouched.evaluated == 0);
    CHECK(untouched.changedCells.empty());

    // The same value again: computed, but nothing changed downstream.
    fixture.setValue(0, 0, 10);
    const RecalcReport same = fixture.engine->recalc({fixture.key(0, 0)});
    CHECK(same.evaluated == 1);
    CHECK(same.changedCells.empty());
}

TEST_CASE("Recalculation follows dependency order and cuts off unchanged values", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(0, 0, 12);
    REQUIRE_FORMULA(fixture, 0, 1, "A1 > 10 ? \"高\" : \"低\"");
    REQUIRE_FORMULA(fixture, 0, 2, "B1 + \"!\"");
    REQUIRE_FORMULA(fixture, 0, 3, "C1 + C1");
    CHECK_TEXT(fixture.value(0, 3), "高!高!");

    // 12 -> 15 keeps B1 at "高": C1 and D1 are skipped.
    fixture.setValue(0, 0, 15);
    RecalcReport report = fixture.engine->recalc({fixture.key(0, 0)});
    CHECK_TEXT(fixture.value(0, 1), "高");
    CHECK(report.evaluated == 1);
    CHECK(report.skipped == 2);
    CHECK(report.changedCells.empty());

    // 15 -> 3 travels all the way.
    fixture.setValue(0, 0, 3);
    report = fixture.engine->recalc({fixture.key(0, 0)});
    CHECK_TEXT(fixture.value(0, 3), "低!低!");
    CHECK(report.evaluated == 3);
    CHECK(report.skipped == 0);
    CHECK(report.changedCells.size() == 3);

    // A fan-in diamond computes the join once.
    FormulaFixture diamond;
    diamond.setValue(0, 0, 1);
    REQUIRE(diamond.setFormula(0, 1, "A1 + 1"));
    REQUIRE(diamond.setFormula(1, 1, "A1 + 2"));
    REQUIRE(diamond.setFormula(2, 1, "B1 + B2"));
    diamond.setValue(0, 0, 5);
    const RecalcReport joined = diamond.engine->recalc({diamond.key(0, 0)});
    CHECK_NUM(diamond.value(2, 1), 13);
    CHECK(joined.evaluated == 3);
}

TEST_CASE("Cell values map to JavaScript values", "[formula][engine]")
{
    FormulaFixture fixture;

    SECTION("blank cells read as null")
    {
        REQUIRE_FORMULA(fixture, 0, 1, "A1 + 5");
        REQUIRE_FORMULA(fixture, 1, 1, "A1 ?? \"空\"");
        REQUIRE_FORMULA(fixture, 2, 1, "A1 == null ? \"yes\" : \"no\"");
        CHECK_NUM(fixture.value(0, 1), 5);
        CHECK_TEXT(fixture.value(1, 1), "空");
        CHECK_TEXT(fixture.value(2, 1), "yes");
    }

    SECTION("text, booleans, dates and durations")
    {
        fixture.setText(0, 0, "订单");
        fixture.setValue(1, 0, 42);
        fixture.model.cellAtPos(fixture.tableId, 2, 0).value = CellValue::boolean(true);
        fixture.model.cellAtPos(fixture.tableId, 3, 0).value = CellValue::dateTime(0);
        fixture.model.cellAtPos(fixture.tableId, 4, 0).value = CellValue::durationMs(90000);

        REQUIRE_FORMULA(fixture, 0, 1, "A1 + \"-\" + A2");
        REQUIRE_FORMULA(fixture, 1, 1, "A2 * 2");
        REQUIRE_FORMULA(fixture, 2, 1, "A3 ? \"是\" : \"否\"");
        REQUIRE_FORMULA(fixture, 3, 1, "A4.getFullYear()");
        REQUIRE_FORMULA(fixture, 4, 1, "A5 / 1000");
        CHECK_TEXT(fixture.value(0, 1), "订单-42");
        CHECK_NUM(fixture.value(1, 1), 84);
        CHECK_TEXT(fixture.value(2, 1), "是");
        CHECK_NUM(fixture.value(3, 1), 1970);
        CHECK_NUM(fixture.value(4, 1), 90);
    }

    SECTION("JSON cells arrive as objects and arrays")
    {
        fixture.model.cellAtPos(fixture.tableId, 0, 0).value = CellValue::json(R"({"items":[10,20]})");
        REQUIRE_FORMULA(fixture, 0, 1, "A1.items[1] + 1");
        REQUIRE_FORMULA(fixture, 1, 1, "JSON.stringify(A1)");
        CHECK_NUM(fixture.value(0, 1), 21);
        CHECK_TEXT(fixture.value(1, 1), R"({"items":[10,20]})");
    }

    SECTION("results become cell values")
    {
        REQUIRE_FORMULA(fixture, 0, 1, "\"x\" + 1");
        REQUIRE_FORMULA(fixture, 1, 1, "1 < 2");
        REQUIRE_FORMULA(fixture, 2, 1, "new Date(2026, 0, 2)");
        REQUIRE_FORMULA(fixture, 3, 1, "[1, 2, 3]");
        REQUIRE_FORMULA(fixture, 4, 1, "({a: 1, b: [true]})");
        REQUIRE_FORMULA(fixture, 5, 1, "null");
        REQUIRE_FORMULA(fixture, 6, 1, "undefined");
        CHECK_TEXT(fixture.value(0, 1), "x1");
        CHECK(fixture.value(1, 1).type() == CellValueType::Boolean);
        CHECK(fixture.value(1, 1).boolean());
        CHECK(fixture.value(2, 1).type() == CellValueType::DateTime);
        CHECK(fixture.value(3, 1).type() == CellValueType::Json);
        CHECK(fixture.value(3, 1).text() == "[1,2,3]");
        CHECK(fixture.value(4, 1).type() == CellValueType::Json);
        CHECK(fixture.value(4, 1).text() == R"({"a":1,"b":[true]})");
        CHECK(fixture.value(5, 1).isEmpty());
        CHECK(fixture.value(6, 1).isEmpty());
    }

    SECTION("statement blocks are formulas too")
    {
        fixture.setValue(0, 0, 21);
        REQUIRE(fixture.setFormula(0, 1, "{ const a = A1; return a * 2; }"));
        REQUIRE(fixture.setFormula(1, 1, "let t = 0; for (let i = 1; i <= 3; i++) t += i; return t;"));
        CHECK_NUM(fixture.value(0, 1), 42);
        CHECK_NUM(fixture.value(1, 1), 6);
    }

    SECTION("ranges are handed over as views")
    {
        // The comma operator evaluates the view and yields a constant.
        REQUIRE_FORMULA(fixture, 0, 3, "(A1:A3, 7)");
        CHECK_NUM(fixture.value(0, 3), 7);
        fixture.setValue(1, 0, 1);
        // The area is a dependency even though its values are not used.
        const RecalcReport report = fixture.engine->recalc({fixture.key(1, 0)});
        CHECK(report.evaluated == 1);
    }
}

TEST_CASE("JavaScript errors become spreadsheet error codes", "[formula][engine]")
{
    FormulaFixture fixture;
    struct Sample {
        const char* source;
        ErrorCode code;
        bool accepted; // false when the tokenizer already rejects the source
    };
    constexpr Sample samples[]{
        {"1 / 0", ErrorCode::DivByZero, true},                        // Infinity
        {"0 / 0", ErrorCode::Value, true},                            // NaN
        {"null.foo", ErrorCode::Type, true},                          // TypeError
        {"noSuchFunction(3)", ErrorCode::Name, true},                 // ReferenceError
        {"throw new Error(\"boom\")", ErrorCode::RuntimeError, true}, // #JS_ERR!
        {"new Array(-1)", ErrorCode::Value, true},                    // RangeError
        {"(A1 +", ErrorCode::Syntax, true},                           // parse error
        {"A1 + 'abc", ErrorCode::Syntax, false},                      // lexical error
    };

    // Column C, away from the cells the sources mention.
    const CellKey sampleCell = fixture.key(0, 2);
    for (const auto& sample : samples) {
        INFO(sample.source);
        std::string error;
        const bool ok = fixture.engine->setFormula(sampleCell, sample.source, &error);
        CHECK(ok == sample.accepted);
        if (!sample.accepted) {
            CHECK_FALSE(error.empty());
        }
        fixture.engine->recalc({sampleCell});
        CHECK_ERR(fixture.value(0, 2), sample.code);
    }

    // A formula that does not parse can be fixed in place.
    fixture.setValue(1, 0, 4);
    REQUIRE_FORMULA(fixture, 0, 0, "A2 * 10");
    CHECK_NUM(fixture.value(0, 0), 40);

    // Errors travel through the cells that read them.
    fixture.engine->setFormula(fixture.key(1, 1), "1 / 0", nullptr);
    fixture.engine->recalc({fixture.key(1, 1)});
    REQUIRE_FORMULA(fixture, 2, 1, "B2 + 100");
    CHECK_ERR(fixture.value(2, 1), ErrorCode::DivByZero);
}

TEST_CASE("Errors raised by the script carry their own code", "[formula][engine][builtins]")
{
    FormulaFixture fixture;
    const char* source = "if (A1 < 0) { throw new FormulaError(\"#VALUE!\", \"不能为负数\"); } return A1 * 2;";
    fixture.setValue(0, 0, 3);
    REQUIRE_FORMULA(fixture, 0, 1, source);
    CHECK_NUM(fixture.value(0, 1), 6);

    fixture.setValue(0, 0, -3);
    fixture.engine->recalc({fixture.key(0, 0)});
    CHECK_ERR(fixture.value(0, 1), ErrorCode::Value);
    CHECK(fixture.value(0, 1).errorMessage() == "不能为负数");

    // An unknown code is still an error, reported as a script error.
    fixture.engine->setFormula(fixture.key(1, 1), "throw new FormulaError(\"#NOPE!\", \"x\")", nullptr);
    fixture.engine->recalc({fixture.key(1, 1)});
    CHECK_ERR(fixture.value(1, 1), ErrorCode::RuntimeError);
}

TEST_CASE("References survive structural changes", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(2, 0, 30);
    // The formula sits in a row and column of its own, clear of the ones
    // the sections below insert, move and delete.
    REQUIRE_FORMULA(fixture, 5, 3, "A3 * 2");
    REQUIRE_NUM(fixture.value(5, 3), 60);

    auto& model = fixture.model;
    const auto after = [&] { return fixture.engine->afterStructureChanged(fixture.tableId); };

    SECTION("rows inserted above move the reference down")
    {
        model.insertRows(fixture.tableId, 0, 2);
        after();
        CHECK(fixture.formulaText(7, 3) == "A5 * 2");
        CHECK_NUM(fixture.value(7, 3), 60);

        model.removeRows(fixture.tableId, 0, 2);
        after();
        CHECK(fixture.formulaText(5, 3) == "A3 * 2");
        CHECK_NUM(fixture.value(5, 3), 60);
    }

    SECTION("columns inserted before move the reference right")
    {
        model.insertColumns(fixture.tableId, 0, 1);
        after();
        CHECK(fixture.formulaText(5, 4) == "B3 * 2");
        CHECK_NUM(fixture.value(5, 4), 60);
    }

    SECTION("moving a row keeps the reference on its cell")
    {
        model.moveRows(fixture.tableId, 2, 1, 0);
        after();
        CHECK(fixture.formulaText(5, 3) == "A1 * 2");
        CHECK_NUM(fixture.value(5, 3), 60);
    }

    SECTION("deleting the referenced row leaves #REF!")
    {
        model.removeRows(fixture.tableId, 2, 1);
        after();
        CHECK_ERR(fixture.value(4, 3), ErrorCode::Ref);
        CHECK(fixture.formulaText(4, 3) == "#REF! * 2");
    }

    SECTION("editing the cell that moved in recomputes the formula")
    {
        model.insertRows(fixture.tableId, 0, 1);
        after();
        fixture.setValue(3, 0, 50);
        fixture.engine->recalc({fixture.key(3, 0)});
        CHECK_NUM(fixture.value(6, 3), 100);
    }
}

TEST_CASE("Ranges grow with the table and follow renames", "[formula][engine][builtins]")
{
    FormulaFixture fixture;
    fixture.setValue(0, 0, 1);
    fixture.setValue(1, 0, 2);
    fixture.setValue(2, 0, 3);
    REQUIRE_FORMULA(fixture, 0, 3, "SUM(A1:A3)");
    CHECK_NUM(fixture.value(0, 3), 6);

    // A row inside the area belongs to it from now on.
    fixture.model.insertRows(fixture.tableId, 1, 1);
    fixture.engine->afterStructureChanged(fixture.tableId);
    CHECK(fixture.formulaText(0, 3) == "SUM(A1:A4)");
    fixture.setValue(1, 0, 10);
    fixture.engine->recalc({fixture.key(1, 0)});
    CHECK_NUM(fixture.value(0, 3), 16);

    // A whole column skips the header band but includes every body row. The
    // formula lives in another table: inside the column it would read itself.
    Table& income = fixture.model.addTable(fixture.sheetId, "收入", 0.0, 300.0, 8, 2);
    income.options.headerRows = 1;
    income.options.footerRows = 1;
    for (int row = 1; row < 7; ++row) {
        cellAt(fixture, income, row, 0).value = CellValue::number(5);
    }
    cellAt(fixture, income, 0, 0).value = CellValue::number(1000);
    cellAt(fixture, income, 7, 0).value = CellValue::number(2000);
    REQUIRE_FORMULA(fixture, 0, 4, "SUM(收入::A:A)");
    CHECK_NUM(fixture.value(0, 4), 30);

    // Renaming the table rewrites what the user sees; the ids did not change.
    REQUIRE(fixture.model.renameObject(income.id(), "2026 收入"));
    fixture.engine->afterStructureChanged(income.id());
    CHECK(fixture.formulaText(0, 4) == "SUM('2026 收入'::A:A)");
    CHECK_NUM(fixture.value(0, 4), 30);
    REQUIRE_FORMULA(fixture, 1, 4, "'2026 收入'::A2 * 2");
    CHECK_NUM(fixture.value(1, 4), 10);
    REQUIRE(fixture.model.renameObject(income.id(), "利润"));
    fixture.engine->afterStructureChanged(income.id());
    CHECK(fixture.formulaText(0, 4) == "SUM(利润::A:A)");
    CHECK(fixture.formulaText(1, 4) == "利润::A2 * 2");
    CHECK_NUM(fixture.value(1, 4), 10);
}

TEST_CASE("Removing a table turns its readers into #REF!", "[formula][engine]")
{
    FormulaFixture fixture;
    Table& other = fixture.model.addTable(fixture.sheetId, "其它", 0.0, 500.0, 4, 3);
    cellAt(fixture, other, 0, 0).value = CellValue::number(21);
    REQUIRE_FORMULA(fixture, 0, 0, "其它::A1 * 2");
    CHECK_NUM(fixture.value(0, 0), 42);

    const EntityId otherId = other.id();
    REQUIRE(fixture.model.removeObject(otherId));
    const RecalcReport report = fixture.engine->afterGridRemoved(otherId);
    CHECK_ERR(fixture.value(0, 0), ErrorCode::Ref);
    CHECK(report.changedCells.size() == 1);
    // The removed table's own formulas are simply gone.
    fixture.engine->recalcAll();
    CHECK_ERR(fixture.value(0, 0), ErrorCode::Ref);
}

TEST_CASE("Title references follow the column header", "[formula][engine]")
{
    FormulaFixture fixture;
    Table& income = fixture.model.addTable(fixture.sheetId, "收入", 0.0, 300.0, 6, 3);
    income.options.headerRows = 1;
    cellAt(fixture, income, 0, 0).value = CellValue::text("一月");
    cellAt(fixture, income, 0, 1).value = CellValue::text("二月");
    cellAt(fixture, income, 4, 0).value = CellValue::number(7);
    cellAt(fixture, income, 4, 1).value = CellValue::number(5);

    // The formula sits in the third column, outside the two it names.
    const auto key = [&](int row, int col) { return CellKey{income.id(), income.rowIdAt(row), income.colIdAt(col)}; };
    REQUIRE(fixture.engine->setFormula(key(4, 2), "@[一月] * @[二月]", nullptr));
    fixture.engine->recalc({key(4, 2)});
    CHECK_NUM(income.valueAt(4, 2), 35);

    // The title is looked up again after every structural change: renaming
    // the header retargets nothing, a new title wins.
    cellAt(fixture, income, 0, 1).value = CellValue::text("三月");
    fixture.engine->recalc({key(0, 1)});
    CHECK_ERR(income.valueAt(4, 2), ErrorCode::Ref);
    cellAt(fixture, income, 0, 1).value = CellValue::text("二月");
    fixture.engine->recalc({key(0, 1)});
    CHECK_NUM(income.valueAt(4, 2), 35);
}

TEST_CASE("Cycles are reported and heal when broken", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.engine->setFormula(fixture.key(0, 0), "B1 + 1", nullptr);
    fixture.engine->setFormula(fixture.key(0, 1), "A1 + 1", nullptr);
    fixture.engine->setFormula(fixture.key(1, 0), "A1 + 1", nullptr); // depends on the cycle
    fixture.engine->setFormula(fixture.key(2, 0), "A3 + 1", nullptr); // refers to itself
    const RecalcReport report = fixture.engine->recalcAll();
    CHECK_ERR(fixture.value(0, 0), ErrorCode::Cycle);
    CHECK_ERR(fixture.value(0, 1), ErrorCode::Cycle);
    CHECK_ERR(fixture.value(1, 0), ErrorCode::Cycle);
    CHECK_ERR(fixture.value(2, 0), ErrorCode::Cycle);
    CHECK(report.cycles.size() == 4);

    // B1 becomes a constant: the rest settles.
    fixture.engine->unregisterCell(fixture.key(0, 1));
    fixture.setValue(0, 1, 41);
    const RecalcReport healed = fixture.engine->recalc({fixture.key(0, 1)});
    CHECK_NUM(fixture.value(0, 0), 42);
    CHECK_NUM(fixture.value(1, 0), 43);
    CHECK_ERR(fixture.value(2, 0), ErrorCode::Cycle);
    // A3 does not read B1, so this run never came near it.
    CHECK(healed.cycles.empty());
    CHECK(healed.changedCells.size() == 2);
}

TEST_CASE("Formulas can be replaced, restored and reloaded", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(0, 0, 6);
    REQUIRE_FORMULA(fixture, 0, 2, "A1 * 2");
    REQUIRE_FORMULA(fixture, 0, 3, "C1 + 1");
    CHECK_NUM(fixture.value(0, 3), 13);

    // The user types a number over the formula in C1.
    const CellKey c1 = fixture.key(0, 2);
    fixture.engine->unregisterCell(c1);
    fixture.setValue(0, 2, 100);
    fixture.engine->recalc({c1});
    CHECK_NUM(fixture.value(0, 3), 101);
    fixture.setValue(0, 0, 7);
    const RecalcReport detached = fixture.engine->recalc({fixture.key(0, 0)});
    CHECK_NUM(fixture.value(0, 2), 100);
    CHECK(detached.evaluated == 0);

    // Undo brings the formula back, with its dependencies.
    REQUIRE(fixture.engine->setFormula(c1, "A1 * 2", nullptr));
    fixture.engine->recalc({c1});
    CHECK_NUM(fixture.value(0, 2), 14);
    CHECK_NUM(fixture.value(0, 3), 15);

    // Loading the file: the graph is rebuilt from the stored references.
    fixture.engine->rebuildAll();
    fixture.setValue(0, 0, 9);
    const RecalcReport all = fixture.engine->recalcAll();
    CHECK(all.evaluated == 2);
    CHECK_NUM(fixture.value(0, 2), 18);
    CHECK_NUM(fixture.value(0, 3), 19);
}

TEST_CASE("Autofill copies formulas with shifted references", "[formula][engine]")
{
    FormulaFixture fixture;
    for (int row = 0; row < 3; ++row) {
        fixture.setValue(row, 0, row + 1);
        fixture.setValue(row, 1, 10);
    }
    REQUIRE_FORMULA(fixture, 0, 2, "A1 * $B$1");
    const CellKey source = fixture.key(0, 2);
    const auto ir = FormulaIr::parse(fixture.model.cellAt(source.tableId, source.rowId, source.colId).formulaIr);
    REQUIRE(ir.has_value());
    for (int row = 1; row < 3; ++row) {
        const Location target{fixture.tableId, row, 2};
        const FormulaIr shifted = fixture.engine->shifted(*ir, Location{fixture.tableId, 0, 2}, target);
        const std::string text = fixture.engine->renderSource(target, shifted);
        CHECK(text == "A" + std::to_string(row + 1) + " * $B$1");
        std::string error;
        INFO(error);
        REQUIRE(fixture.engine->setFormula(fixture.key(row, 2), text, &error));
    }
    fixture.engine->recalcAll();
    CHECK_NUM(fixture.value(1, 2), 20);
    CHECK_NUM(fixture.value(2, 2), 30);
    fixture.setValue(1, 0, 5);
    fixture.engine->recalc({fixture.key(1, 0)});
    CHECK_NUM(fixture.value(1, 2), 50);
    CHECK_NUM(fixture.value(2, 2), 30);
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

    fixture.setValue(0, 0, 500);
    REQUIRE_FORMULA(fixture, 0, 1, "calcTax(A1) * 2");
    REQUIRE_FORMULA(fixture, 1, 1, "finance_utils.calcTax(A1)");
    REQUIRE_FORMULA(fixture, 2, 1, "double(A1)");
    // calcTax(500) = double(500) * 0.1 = 100.
    CHECK_NUM(fixture.value(0, 1), 200);
    CHECK_NUM(fixture.value(1, 1), 100);
    CHECK_NUM(fixture.value(2, 1), 1000);

    // Only functions are published; a plain const stays inside its module.
    fixture.engine->setFormula(fixture.key(3, 1), "rate", nullptr);
    fixture.engine->recalc({fixture.key(3, 1)});
    CHECK_ERR(fixture.value(3, 1), ErrorCode::Name);

    // Editing a module recomputes exactly the formulas that call it.
    main.code = "import { double } from \"./helpers.js\";\nexport function calcTax(taxable) { return double(taxable) * 0.2; }\n";
    fixture.model.setCustomFunctions({helpers, main});
    const std::vector<std::string> reloaded = fixture.engine->loadCustomFunctions();
    INFO("reload errors: " << joinLines(reloaded));
    REQUIRE(reloaded.empty());
    const RecalcReport report = fixture.engine->afterCustomFunctionChanged("calcTax");
    CHECK_NUM(fixture.value(0, 1), 400);
    CHECK_NUM(fixture.value(1, 1), 200);
    CHECK_NUM(fixture.value(2, 1), 1000);
    CHECK(report.evaluated == 2);
    CHECK(report.changedCells.size() == 2);

    // A function that disappears leaves #NAME! behind.
    fixture.model.setCustomFunctions({helpers});
    REQUIRE(fixture.engine->loadCustomFunctions().empty());
    fixture.engine->afterCustomFunctionChanged("calcTax");
    CHECK_ERR(fixture.value(0, 1), ErrorCode::Name);
    CHECK_ERR(fixture.value(1, 1), ErrorCode::Name);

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
    REQUIRE_FORMULA(fixture, 0, 0, "ok(4) + SUM(1, 2)");
    CHECK_NUM(fixture.value(0, 0), 7);
}

TEST_CASE("Runaway scripts are stopped without taking the engine down", "[formula][engine]")
{
    SECTION("the time limit")
    {
        EngineSettings settings;
        settings.jsTimeoutMs = 80;
        FormulaFixture fixture{settings};
        fixture.engine->setFormula(fixture.key(0, 0), "while (true) {}", nullptr);
        const RecalcReport report = fixture.engine->recalc({fixture.key(0, 0)});
        CHECK_ERR(fixture.value(0, 0), ErrorCode::Timeout);
        CHECK(report.elapsedMs < 2000.0);
        REQUIRE_FORMULA(fixture, 1, 0, "1 + 1");
        CHECK_NUM(fixture.value(1, 0), 2);
    }

    SECTION("the memory limit")
    {
        EngineSettings settings;
        settings.jsTimeoutMs = 10000;
        settings.memoryLimitBytes = std::size_t{4} << 20;
        FormulaFixture fixture{settings};
        fixture.engine->setFormula(fixture.key(0, 0), "let a = []; while (true) { a.push(new Array(20000).fill(1)); }", nullptr);
        fixture.engine->recalc({fixture.key(0, 0)});
        CHECK_ERR(fixture.value(0, 0), ErrorCode::OutOfMemory);
        REQUIRE_FORMULA(fixture, 1, 0, "[1, 2, 3]");
        CHECK(fixture.value(1, 0).text() == "[1,2,3]");
    }

    SECTION("endless recursion")
    {
        EngineSettings settings;
        settings.jsTimeoutMs = 5000;
        FormulaFixture fixture{settings};
        fixture.engine->setFormula(fixture.key(0, 0), "function f() { return f(); } f()", nullptr);
        const RecalcReport report = fixture.engine->recalc({fixture.key(0, 0)});
        CHECK(fixture.value(0, 0).isError());
        CHECK_FALSE(isError(fixture.value(0, 0), ErrorCode::Timeout));
        CHECK(report.elapsedMs < 3000.0);
        REQUIRE_FORMULA(fixture, 1, 0, "1 + 1");
        CHECK_NUM(fixture.value(1, 0), 2);
    }

    SECTION("the caller cancels between cells")
    {
        FormulaFixture fixture;
        REQUIRE_FORMULA(fixture, 0, 1, "A1 * 2");
        REQUIRE_FORMULA(fixture, 0, 2, "B1 * 2");
        int polls = 0;
        const RecalcReport report = fixture.engine->recalc({fixture.key(0, 0)}, [&polls] { return ++polls > 1; });
        CHECK(report.cancelled);
        CHECK(report.evaluated == 0);
        CHECK(report.pending.size() == 2);
        // The next run without cancellation finishes the work.
        const RecalcReport finished = fixture.engine->recalcAll();
        CHECK(finished.evaluated == 2);
        CHECK_NUM(fixture.value(0, 2), 0);
    }
}

TEST_CASE("Query tables refresh and feed formulas", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(0, 0, 3);
    fixture.setValue(1, 0, 4);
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
        REQUIRE_FORMULA(fixture, 0, 4, "汇总::A2 * 10");
        CHECK_ERR(fixture.value(0, 4), ErrorCode::Ref); // no row before the first run
        const RecalcReport first = fixture.engine->recalcAll();
        CHECK(first.refreshed == 1);
        CHECK(first.changedQueryTables.size() == 1);
        CHECK(first.changedQueryTables[0] == queryId);
        CHECK_NUM(fixture.value(0, 4), 70);

        fixture.setValue(1, 0, 6);
        const RecalcReport second = fixture.engine->recalc({fixture.key(1, 0)});
        CHECK(second.refreshed == 1);
        CHECK_NUM(fixture.value(0, 4), 90);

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
        REQUIRE_FORMULA(fixture, 0, 0, "汇总::A2 * 10");
        INFO("query error: " << table->lastError);
        const RecalcReport report = fixture.engine->recalcAll();
        CHECK(table->lastError == "#SQL_CYCLE!");
        CHECK_ERR(fixture.value(0, 0), ErrorCode::Cycle);
        CHECK(report.cycles.size() == 2);
        CHECK(report.changedQueryTables.size() == 1);

        // Replacing the formula with a number opens the loop.
        fixture.engine->unregisterCell(fixture.key(0, 0));
        fixture.setValue(0, 0, 5);
        const RecalcReport healed = fixture.engine->recalc({fixture.key(0, 0)});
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

TEST_CASE("The editor can compile and preview a formula without storing it", "[formula][engine]")
{
    FormulaFixture fixture;
    fixture.setValue(0, 0, 3);
    fixture.setValue(0, 1, 4);
    // A formula in C1 reads the row of its own table.
    const Location where{fixture.tableId, 0, 2};

    const CompileResult compiled = fixture.engine->compile(where, "A1 + 收入::B2  /* x */ + B1");
    REQUIRE(compiled.ok);
    REQUIRE(compiled.sourceSpans.size() == 3);
    CHECK(compiled.sourceSpans[0].start == 0);
    CHECK(compiled.sourceSpans[0].length == 2); // A1
    CHECK(compiled.sourceSpans[1].length == std::string_view("收入::B2").size());
    CHECK(compiled.sourceSpans[1].start == 5);
    CHECK(compiled.sourceSpans[2].start == std::string_view("A1 + 收入::B2  /* x */ + ").size());
    CHECK(compiled.sourceSpans[2].length == 2); // B1
    CHECK(compiled.sourceSpans[0].slot == 0);
    CHECK(compiled.sourceSpans[1].slot == 1);
    CHECK(compiled.sourceSpans[2].slot == 2);

    // Nothing is written: A1 stays as it was after a preview.
    const CellValue before = fixture.value(0, 2);
    std::string error;
    const auto value = fixture.engine->preview(where, "A1 + B1", &error);
    REQUIRE(value.has_value());
    CHECK(isNumber(*value, 7));
    CHECK(error.empty());
    CHECK(fixture.value(0, 2) == before);
    CHECK(fixture.engine->recalcAll().evaluated == 0);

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
    fixture.setValue(0, 0, 2);
    fixture.setValue(1, 0, 3);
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
        fixture.setValue(0, 0, 1);
        fixture.setValue(1, 0, 2);
        fixture.setText(2, 0, "三");
        fixture.setValue(3, 0, 4);
        REQUIRE_FORMULA(fixture, 0, 2, "SUM(A1:A5)");
        REQUIRE_FORMULA(fixture, 1, 2, "AVG(A1:A4)");
        REQUIRE_FORMULA(fixture, 2, 2, "COUNT(A1:A5)");
        REQUIRE_FORMULA(fixture, 3, 2, "A1:A5.filter(v => v > 1).sum()");
        CHECK_NUM(fixture.value(0, 2), 7);
        CHECK_NEAR(fixture.value(1, 2), 7.0 / 3.0);
        CHECK_NUM(fixture.value(2, 2), 3);
        CHECK_NUM(fixture.value(3, 2), 6);

        fixture.engine->setFormula(fixture.key(4, 0), "1 / 0", nullptr);
        const RecalcReport report = fixture.engine->recalc({fixture.key(4, 0)});
        // The error cell itself and the three formulas whose range reaches A5;
        // AVG(A1:A4) is not affected.
        REQUIRE(report.changedCells.size() == 4);
        CHECK_ERR(fixture.value(0, 2), ErrorCode::DivByZero);
        CHECK_ERR(fixture.value(3, 2), ErrorCode::DivByZero);
    }

    SECTION("IFERROR catches what its first argument throws")
    {
        fixture.setValue(0, 0, 4);
        REQUIRE_FORMULA(fixture, 0, 1, "IFERROR(A1 / A2, \"除数为空\")");
        REQUIRE_FORMULA(fixture, 1, 1, "ISERROR(A1 / A2)");
        REQUIRE_FORMULA(fixture, 2, 1, "IFERROR(SUM(A1:A2), -1)");
        CHECK_TEXT(fixture.value(0, 1), "除数为空");
        CHECK(fixture.value(1, 1).boolean());
        CHECK_NUM(fixture.value(2, 1), 4);

        fixture.setValue(0, 0, 4);
        fixture.setValue(1, 0, 2);
        fixture.engine->recalc({fixture.key(1, 0)});
        CHECK_NUM(fixture.value(0, 1), 2);
        CHECK_FALSE(fixture.value(1, 1).boolean());
    }

    SECTION("errors caught in JavaScript keep their code")
    {
        fixture.engine->setFormula(fixture.key(0, 0), "1 / 0", nullptr);
        REQUIRE(fixture.setFormula(0, 1, "try { A1 + 1; return \"ok\"; } catch (e) { return e.code; }"));
        fixture.engine->recalc({fixture.key(0, 0)});
        CHECK_TEXT(fixture.value(0, 1), "#DIV/0!");
    }

    SECTION("lookup and reference helpers see the range's shape")
    {
        fixture.setValue(0, 0, 10);
        fixture.setValue(1, 0, 20);
        fixture.setValue(2, 0, 30);
        REQUIRE_FORMULA(fixture, 0, 3, "ROWS(A1:A3) * 10 + COLS(A1:B2)");
        REQUIRE_FORMULA(fixture, 1, 3, "ROW() * 100 + COL()");
        REQUIRE_FORMULA(fixture, 2, 3, "INDEX(A1:A3, 2)");
        CHECK_NUM(fixture.value(0, 3), 32);
        CHECK_NUM(fixture.value(1, 3), 204);
        CHECK_NUM(fixture.value(2, 3), 20);
    }

    SECTION("volatile formulas are recomputed by a full recalculation")
    {
        REQUIRE_FORMULA(fixture, 0, 0, "RAND()");
        const double first = fixture.value(0, 0).number();
        CHECK(first >= 0.0);
        CHECK(first < 1.0);
        const RecalcReport report = fixture.engine->recalc({fixture.key(5, 5)});
        CHECK(report.evaluated == 0);
        const RecalcReport all = fixture.engine->recalcAll();
        CHECK(all.evaluated == 1);
        CHECK(fixture.value(0, 0).number() != first);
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
