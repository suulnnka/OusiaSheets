#include <catch2/catch_all.hpp>

#include "io/JsonCodec.h"
#include "core/model/Document.h"
#include "core/types/CellFormat.h"

#include <string>

using namespace ousia;
using namespace ousia::core;

namespace {

struct Fixture {
    core::DocumentModel model;
    core::DocumentChangeEventCollector events;
    core::EntityId sheetId;

    Fixture()
    {
        model.setEventSink(&events);
        model.resetToNew();
        events.clear();
        sheetId = model.sheets().front().id;
    }
};

} // namespace

TEST_CASE("importJson accepts arrays of objects", "[io][json]")
{
    Fixture fixture;
    core::Table* table = nullptr;
    const std::string text = R"([{"a":1,"b":"x"},{"a":true,"c":"2026-01-05"},{"b":"laggard"}])";
    REQUIRE(io::importJson(fixture.model, fixture.sheetId, text, "Rows", table).ok);
    REQUIRE(table != nullptr);

    // Keys collect in first-seen order across the objects: a, b, then c.
    CHECK(table->headerRows() == 1);
    CHECK(table->headerCols() == 1);
    REQUIRE(table->rowCount() == 4); // header row + 3 data rows
    REQUIRE(table->colCount() == 4); // header column + a, b, c
    CHECK(table->valueAt(0, 1).text() == "a");
    CHECK(table->valueAt(0, 2).text() == "b");
    CHECK(table->valueAt(0, 3).text() == "c");

    CHECK(table->valueAt(1, 1).type() == core::CellValueType::Number);
    CHECK(table->valueAt(1, 1).number() == 1.0);
    CHECK(table->valueAt(1, 2).text() == "x");
    CHECK(table->valueAt(2, 1).type() == core::CellValueType::Boolean);
    CHECK(table->valueAt(2, 2).isEmpty()); // missing key leaves the cell absent
    CHECK_FALSE(table->hasCell(2, 2));
    CHECK(table->valueAt(2, 3).type() == core::CellValueType::DateTime);
    CHECK(table->valueAt(3, 2).text() == "laggard");
    CHECK(table->valueAt(3, 1).isEmpty());

    // A key first seen on a later object extends the header row regardless of
    // where it would sort.
    core::Table* order = nullptr;
    REQUIRE(io::importJson(fixture.model, fixture.sheetId, R"([{"b":1},{"a":2}])", "Order", order).ok);
    CHECK(order->valueAt(0, 1).text() == "b");
    CHECK(order->valueAt(0, 2).text() == "a");
    CHECK(order->valueAt(1, 1).number() == 1.0);
    CHECK(order->valueAt(2, 2).number() == 2.0);
}

TEST_CASE("importJson accepts arrays of arrays", "[io][json]")
{
    Fixture fixture;
    core::Table* table = nullptr;
    const std::string text = R"([["h1","h2"],[1,2.5],["x",null]])";
    REQUIRE(io::importJson(fixture.model, fixture.sheetId, text, "Rows", table).ok);
    REQUIRE(table != nullptr);
    REQUIRE(table->rowCount() == 3);
    REQUIRE(table->colCount() == 3);
    CHECK(table->valueAt(0, 1).text() == "h1");
    CHECK(table->valueAt(0, 2).text() == "h2");
    CHECK(table->valueAt(1, 1).number() == 1.0);
    CHECK(table->valueAt(1, 2).number() == 2.5);
    CHECK(table->valueAt(2, 1).text() == "x");
    CHECK_FALSE(table->hasCell(2, 2)); // null leaves the cell empty

    // A data row may introduce columns beyond the header; they stay unlabelled.
    core::Table* wide = nullptr;
    REQUIRE(io::importJson(fixture.model, fixture.sheetId, R"([["h"],[1,2]])", "Wide", wide).ok);
    CHECK(wide->colCount() == 3);
    CHECK(wide->valueAt(0, 2).isEmpty());
    CHECK(wide->valueAt(1, 2).number() == 2.0);
}

TEST_CASE("importJson treats a single object as one row", "[io][json]")
{
    Fixture fixture;
    core::Table* table = nullptr;
    REQUIRE(io::importJson(fixture.model, fixture.sheetId, R"({"p":1,"rate":"12.5%","code":"00123"})", "One", table).ok);
    REQUIRE(table != nullptr);
    REQUIRE(table->rowCount() == 2); // header + one data row
    REQUIRE(table->colCount() == 4); // header column + the three keys
    // core::Json objects keep their keys sorted, so the columns are ordered
    // code, p, rate.
    CHECK(table->valueAt(0, 1).text() == "code");
    CHECK(table->valueAt(0, 2).text() == "p");
    CHECK(table->valueAt(0, 3).text() == "rate");
    CHECK(table->valueAt(1, 2).number() == 1.0);

    // Strings go through the typed-input rules: percents and leading zeros.
    const core::Cell* rate = table->cell(table->rowIdAt(1), table->colIdAt(3));
    REQUIRE(rate != nullptr);
    CHECK(rate->value.type() == core::CellValueType::Number);
    CHECK(rate->value.number() == Catch::Approx(0.125));
    REQUIRE(rate->formatId != 0);
    const core::CellFormat* format = fixture.model.formats().find(rate->formatId);
    REQUIRE(format != nullptr);
    CHECK(format->kind == core::FormatKind::Percent);

    const core::Cell* code = table->cell(table->rowIdAt(1), table->colIdAt(1));
    REQUIRE(code != nullptr);
    CHECK(code->value.type() == core::CellValueType::String);
    CHECK(code->value.text() == "00123");
}

TEST_CASE("importJson rejects malformed or unsupported documents", "[io][json]")
{
    Fixture fixture;
    core::Table* table = nullptr;

    SECTION("parser errors are reported verbatim")
    {
        const core::Status status = io::importJson(fixture.model, fixture.sheetId, R"({"a":)", "Broken", table);
        CHECK_FALSE(status.ok);
        CHECK(table == nullptr);
        CHECK(status.message.rfind("JSON import", 0) == 0);
        CHECK(status.message.size() > std::string("JSON import").size());
    }
    SECTION("an empty array has no header")
    {
        CHECK_FALSE(io::importJson(fixture.model, fixture.sheetId, "[]", "Empty", table).ok);
    }
    SECTION("scalars are not tables")
    {
        CHECK_FALSE(io::importJson(fixture.model, fixture.sheetId, "42", "Scalar", table).ok);
        CHECK_FALSE(io::importJson(fixture.model, fixture.sheetId, R"("text")", "String", table).ok);
    }
    SECTION("arrays of scalars are not tables")
    {
        CHECK_FALSE(io::importJson(fixture.model, fixture.sheetId, "[1,2,3]", "Scalars", table).ok);
    }
    SECTION("array rows must match the first row's shape")
    {
        CHECK_FALSE(io::importJson(fixture.model, fixture.sheetId, R"([["h"],5])", "Mixed", table).ok);
    }
    SECTION("object rows must all be objects")
    {
        CHECK_FALSE(io::importJson(fixture.model, fixture.sheetId, R"([{"a":1},[2]])", "Mixed", table).ok);
    }
}

TEST_CASE("nested JSON values are stored as JSON text and re-exported", "[io][json]")
{
    Fixture fixture;
    core::Table* table = nullptr;
    const std::string text = R"([{"v":{"k":[1,2]}},{"v":null},{"v":[3,false]}])";
    REQUIRE(io::importJson(fixture.model, fixture.sheetId, text, "Nested", table).ok);
    REQUIRE(table != nullptr);
    REQUIRE(table->rowCount() == 4);
    REQUIRE(table->colCount() == 2);

    const core::Cell* nested = table->cell(table->rowIdAt(1), table->colIdAt(1));
    REQUIRE(nested != nullptr);
    CHECK(nested->value.type() == core::CellValueType::Json);
    CHECK(nested->value.text() == R"({"k":[1,2]})");
    CHECK_FALSE(table->hasCell(2, 1)); // null stays empty
    const core::Cell* list = table->cell(table->rowIdAt(3), table->colIdAt(1));
    REQUIRE(list != nullptr);
    CHECK(list->value.text() == "[3,false]");

    // The export emits stored documents as JSON structure, blanks as null.
    CHECK(io::exportJson(*table, false)
        == R"([{"A":null,"v":{"k":[1,2]}},{"A":null,"v":null},{"A":null,"v":[3,false]}])");
}

TEST_CASE("exportJson writes one object per body row", "[io][json]")
{
    Fixture fixture;
    const core::EntityId tableId = fixture.model.addTable(fixture.sheetId, "Grid", 0.0, 0.0, 4, 3).id();
    core::Table& table = *fixture.model.tableById(tableId);

    fixture.model.cellAtPos(tableId, 0, 1).value = core::CellValue::text("qty");
    fixture.model.cellAtPos(tableId, 0, 2).value = core::CellValue::text("note");
    fixture.model.cellAtPos(tableId, 1, 0).value = core::CellValue::text("r1");
    fixture.model.cellAtPos(tableId, 1, 1).value = core::CellValue::number(2.0);
    fixture.model.cellAtPos(tableId, 1, 2).value = core::CellValue::text("x");
    fixture.model.cellAtPos(tableId, 2, 1).value = core::CellValue::number(2.5);
    fixture.model.cellAtPos(tableId, 2, 2).value = core::CellValue::boolean(true);

    SECTION("typed values")
    {
        CHECK(io::exportJson(table, false)
            == R"([{"A":"r1","note":"x","qty":2},{"A":null,"note":true,"qty":2.5},{"A":null,"note":null,"qty":null}])");
    }
    SECTION("formatted values become display text")
    {
        CHECK(io::exportJson(table, true)
            == R"([{"A":"r1","note":"x","qty":"2"},{"A":null,"note":"true","qty":"2.5"},{"A":null,"note":null,"qty":null}])");
    }
    SECTION("pooled formats apply when formatting")
    {
        core::Cell& percent = fixture.model.cellAtPos(tableId, 1, 1);
        percent.value = core::CellValue::number(0.125);
        const std::int32_t percentFormat = fixture.model.internFormat(core::CellFormat::defaultsFor(core::FormatKind::Percent));
        fixture.model.setCellFormat(tableId, table.rowIdAt(1), table.colIdAt(1), percentFormat);
        CHECK(io::exportJson(table, true, &fixture.model.formats())
            == R"([{"A":"r1","note":"x","qty":"12.5%"},{"A":null,"note":"true","qty":"2.5"},{"A":null,"note":null,"qty":null}])");
        // formatted == false ignores formats and exports raw values.
        CHECK(io::exportJson(table, false, &fixture.model.formats())
            == R"([{"A":"r1","note":"x","qty":0.125},{"A":null,"note":true,"qty":2.5},{"A":null,"note":null,"qty":null}])");
    }
    SECTION("hidden rows and columns are skipped")
    {
        fixture.model.setRowHidden(tableId, 2, true);
        fixture.model.setColumnHidden(tableId, 2, true);
        CHECK(io::exportJson(table, false) == R"([{"A":"r1","qty":2},{"A":null,"qty":null}])");
    }
    SECTION("unlabelled columns fall back to column letters")
    {
        CHECK(io::exportJson(table, false).find(R"("A":)") != std::string::npos);
        const core::EntityId blankId = fixture.model.addTable(fixture.sheetId, "Blank", 0.0, 400.0, 2, 2).id();
        fixture.model.cellAtPos(blankId, 1, 1).value = core::CellValue::number(7.0);
        CHECK(io::exportJson(*fixture.model.tableById(blankId), false) == R"([{"A":null,"B":7}])");
    }
    SECTION("an empty body exports as an empty array")
    {
        const core::EntityId emptyId = fixture.model.addTable(fixture.sheetId, "Only", 0.0, 800.0, 1, 2).id();
        CHECK(io::exportJson(*fixture.model.tableById(emptyId), false) == "[]");
    }
}

TEST_CASE("JSON import is announced through the model", "[io][json]")
{
    Fixture fixture;
    core::Table* table = nullptr;
    REQUIRE(io::importJson(fixture.model, fixture.sheetId, R"([["h"],[1]])", "Announced", table).ok);
    REQUIRE(table != nullptr);
    CHECK(table->name() == "Announced");

    bool sawCells = false;
    bool sawObjectAdded = false;
    for (const auto& event : fixture.events.events) {
        sawCells = sawCells || event.kind == core::DocumentChangeEvent::Kind::CellsChanged;
        sawObjectAdded = sawObjectAdded || event.kind == core::DocumentChangeEvent::Kind::ObjectAdded;
    }
    CHECK(sawCells);
    CHECK(sawObjectAdded);
}
