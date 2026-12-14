#include <catch2/catch_all.hpp>

#include "core/model/Document.h"

#include <algorithm>

using namespace ousia::core;

namespace {

struct Fixture {
    DocumentModel model;
    DocumentChangeEventCollector events;
    EntityId sheetId;
    EntityId tableId;

    Fixture(int rows = 10, int cols = 5)
    {
        model.setEventSink(&events);
        model.resetToNew();
        events.clear();
        sheetId = model.sheets().front().id;
        tableId = model.addTable(sheetId, "Data", 100.0, 100.0, rows, cols).id();
        events.clear();
    }

    Table& table() { return *model.tableById(tableId); }
};

std::vector<std::int64_t> keysOfRows(const Table& table)
{
    std::vector<std::int64_t> keys;
    for (const auto& row : table.rows) {
        keys.push_back(row.orderKey);
    }
    return keys;
}

bool sortedKeys(const Table& table)
{
    const std::vector<std::int64_t> keys = keysOfRows(table);
    return std::is_sorted(keys.begin(), keys.end());
}

bool hasDuplicateKeys(const Table& table)
{
    const std::vector<std::int64_t> keys = keysOfRows(table);
    return std::adjacent_find(keys.begin(), keys.end()) != keys.end();
}

} // namespace

TEST_CASE("Table rows and columns keep stable ids across insertions", "[core][table]")
{
    Fixture fixture(5, 3);
    Table& table = fixture.table();
    const auto originalRows = table.rowIds();

    const auto inserted = fixture.model.insertRows(fixture.tableId, 2, 2);
    REQUIRE(inserted.size() == 2);
    REQUIRE(table.rowCount() == 7);
    CHECK(table.rowIdAt(2) == inserted[0]);
    CHECK(table.rowIdAt(3) == inserted[1]);
    // Untouched rows keep their ids and only shift position.
    CHECK(table.rowIdAt(4) == originalRows[2]);
    CHECK(table.rowIdAt(0) == originalRows[0]);
    CHECK(table.rowPos(originalRows[4]) == 6);
    CHECK(sortedKeys(table));
}

TEST_CASE("Table order keys split gaps and rebalance when exhausted", "[core][table]")
{
    Fixture fixture(3, 2);
    Table& table = fixture.table();
    const std::int64_t step = Table::kOrderKeyStep;
    REQUIRE(keysOfRows(table) == std::vector<std::int64_t>{0, step, 2 * step});
    const EntityId originalFront = table.rowIdAt(0);

    // Inserting repeatedly at the same spot halves the gap each time.
    for (int i = 0; i < 16; ++i) {
        fixture.model.insertRows(fixture.tableId, 1, 1);
    }
    REQUIRE(table.rowCount() == 19);
    CHECK(sortedKeys(table));
    CHECK_FALSE(hasDuplicateKeys(table));
    // 65536 halved sixteen times leaves a gap of exactly 2: still no renumber.
    CHECK(keysOfRows(table) == std::vector<std::int64_t>({0, 1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096,
        8192, 16384, 32768, 65536, 131072}));

    // The seventeenth insertion exhausts the gap: the table is renumbered to
    // full steps and every row record has to be rewritten. That is one event
    // for the records; the new row is reported as new in its own, so that
    // every formula column computes it.
    fixture.events.clear();
    fixture.model.insertRows(fixture.tableId, 1, 1);
    REQUIRE(table.rowCount() == 20);
    CHECK(keysOfRows(table) == std::vector<std::int64_t>({0, step / 2, step, 2 * step, 3 * step, 4 * step, 5 * step,
        6 * step, 7 * step, 8 * step, 9 * step, 10 * step, 11 * step, 12 * step, 13 * step, 14 * step, 15 * step,
        16 * step, 17 * step, 18 * step}));
    using Change = DocumentChangeEvent;
    REQUIRE(fixture.events.events.size() == 2);
    CHECK(fixture.events.events[0].kind == Change::Kind::RowsChanged);
    CHECK(fixture.events.events[0].rowChange == Change::RowChange::Record);
    CHECK(fixture.events.events[0].rowIds == table.rowIds());
    CHECK(fixture.events.events[1].kind == Change::Kind::RowsChanged);
    CHECK(fixture.events.events[1].rowChange == Change::RowChange::Inserted);
    REQUIRE(fixture.events.events[1].rowIds.size() == 1);
    CHECK(table.rowPos(fixture.events.events[1].rowIds.front()) == 1);

    // Nothing goes in above the header row: a row asked for there is
    // inserted right below it, as the inserted rows were above.
    fixture.events.clear();
    const auto belowHeader = fixture.model.insertRows(fixture.tableId, 0, 1);
    REQUIRE(belowHeader.size() == 1);
    CHECK(table.rowPos(belowHeader.front()) == 1);
    CHECK(table.rowIdAt(0) == originalFront);
    CHECK(sortedKeys(table));
    REQUIRE(fixture.events.events.size() == 1); // no renumber: the new row only
    CHECK(fixture.events.events.front().rowChange == Change::RowChange::Inserted);
    CHECK(fixture.events.events.front().rowIds == belowHeader);
}

TEST_CASE("Inserting in front of the first column extends the key range downwards", "[core][table]")
{
    Fixture fixture(3, 3);
    Table& table = fixture.table();
    const std::int64_t step = Table::kOrderKeyStep;

    fixture.events.clear();
    const auto inserted = fixture.model.insertColumns(fixture.tableId, 0, 1);
    REQUIRE(inserted.size() == 1);
    std::vector<std::int64_t> keys;
    for (const auto& column : table.cols) {
        keys.push_back(column.orderKey);
    }
    CHECK(keys.front() == -step);
    CHECK(std::is_sorted(keys.begin(), keys.end()));
    REQUIRE(fixture.events.events.size() == 1); // no renumber: the new column only
    CHECK(fixture.events.events.front().colChange == DocumentChangeEvent::ColumnChange::Inserted);
}

TEST_CASE("Table rows can be erased, moved and reordered", "[core][table]")
{
    Fixture fixture(5, 3);
    Table& table = fixture.table();
    const auto ids = table.rowIds(); // a b c d e

    SECTION("erasing keeps the other ids")
    {
        fixture.model.removeRows(fixture.tableId, 1, 2);
        REQUIRE(table.rowCount() == 3);
        CHECK(table.rowIds() == std::vector<EntityId>{ids[0], ids[3], ids[4]});
        CHECK(table.rowPos(ids[1]) == -1);
    }

    SECTION("moving down")
    {
        fixture.model.moveRows(fixture.tableId, 1, 1, 3);
        REQUIRE(table.rowCount() == 5);
        CHECK(table.rowIds() == std::vector<EntityId>{ids[0], ids[2], ids[1], ids[3], ids[4]});
        CHECK(sortedKeys(table));
    }

    SECTION("the header row stays on top")
    {
        // A move that would take it, or put another row above it, is cut back
        // to the rows below it.
        fixture.model.moveRows(fixture.tableId, 0, 1, 4);
        fixture.model.moveRows(fixture.tableId, 3, 1, 0);
        fixture.model.moveRows(fixture.tableId, 3, 1, 1);
        CHECK(table.rowIds() == std::vector<EntityId>{ids[0], ids[3], ids[1], ids[2], ids[4]});
        CHECK(sortedKeys(table));
        CHECK(table.rowIdAt(0) == ids[0]);
        // It is never removed either: a removal that names it starts below it.
        fixture.model.removeRows(fixture.tableId, 0, 2);
        CHECK(table.rowIds() == std::vector<EntityId>{ids[0], ids[2], ids[4]});
        fixture.model.removeRows(fixture.tableId, 0, 10);
        CHECK(table.rowIds() == std::vector<EntityId>{ids[0]});
        CHECK(table.headerRows() == 1);
        CHECK(table.isHeaderRow(ids[0]));
        CHECK_FALSE(table.isHeaderRow(ids[1]));
    }

    SECTION("reorder restores a stored order")
    {
        const std::vector<EntityId> order{ids[0], ids[4], ids[3], ids[2], ids[1]};
        fixture.model.reorderRows(fixture.tableId, order);
        CHECK(table.rowIds() == order);
        CHECK(keysOfRows(table) == std::vector<std::int64_t>({0, Table::kOrderKeyStep, 2 * Table::kOrderKeyStep, 3 * Table::kOrderKeyStep, 4 * Table::kOrderKeyStep}));
        // A list that is not a permutation is ignored.
        fixture.model.reorderRows(fixture.tableId, {ids[0], ids[0], ids[1], ids[2], ids[3]});
        CHECK(table.rowIds() == order);
        // So is one that does not keep the header row first.
        fixture.model.reorderRows(fixture.tableId, {ids[1], ids[0], ids[2], ids[3], ids[4]});
        CHECK(table.rowIds() == order);
    }

    SECTION("columns follow the same rules, without a band that stays")
    {
        REQUIRE(table.colCount() == 3);
        const std::vector<EntityId> colIds = table.colIds();
        fixture.model.moveColumns(fixture.tableId, 0, 1, 2);
        CHECK(table.colIds() == std::vector<EntityId>{colIds[1], colIds[0], colIds[2]});
        fixture.model.moveColumns(fixture.tableId, 1, 1, 0);
        CHECK(table.colIds() == std::vector<EntityId>{colIds[0], colIds[1], colIds[2]});
        // A block moved to the front extends the key range downwards.
        fixture.model.moveColumns(fixture.tableId, 1, 2, 0);
        CHECK(table.colIds() == std::vector<EntityId>{colIds[1], colIds[2], colIds[0]});
        CHECK(table.cols.front().orderKey == -2 * Table::kOrderKeyStep);
        std::vector<std::int64_t> keys;
        for (const auto& column : table.cols) {
            keys.push_back(column.orderKey);
        }
        CHECK(std::is_sorted(keys.begin(), keys.end()));
        CHECK(table.colPos(colIds[2]) == 1);
        fixture.model.removeColumns(fixture.tableId, 1, 1);
        CHECK(table.colIds() == std::vector<EntityId>{colIds[1], colIds[0]});
    }
}

TEST_CASE("Table cells are stored sparsely by stable ids", "[core][table]")
{
    Fixture fixture;
    Table& table = fixture.table();
    const EntityId rowId = table.rowIdAt(2);
    const EntityId colId = table.colIdAt(1);

    CHECK_FALSE(table.hasCell(2, 1));
    CHECK(table.valueAt(2, 1).isEmpty());

    Cell& cell = fixture.model.cellAt(fixture.tableId, rowId, colId);
    cell.value = CellValue::number(42.0);
    CHECK(table.hasCell(2, 1));
    CHECK(table.valueAt(2, 1).number() == 42.0);
    REQUIRE(fixture.events.events.size() == 1);
    CHECK(fixture.events.events.front().kind == DocumentChangeEvent::Kind::CellsChanged);

    // A row inserted above shifts the position but not the id lookup.
    fixture.model.insertRows(fixture.tableId, 0, 1);
    CHECK(table.rowPos(rowId) == 3);
    CHECK(table.valueAt(3, 1).number() == 42.0);

    // Clearing the content prunes the record.
    fixture.model.eraseCell(fixture.tableId, rowId, colId);
    CHECK_FALSE(table.hasCell(3, 1));
    CHECK(table.cell(rowId, colId) == nullptr);

    // The id survives and reappears after writing again.
    fixture.model.cellAtPos(fixture.tableId, 3, 1).value = CellValue::text("x");
    CHECK(table.valueAt(3, 1).text() == "x");
    CHECK(table.lastUsedRow() == 3);
}

TEST_CASE("Table header, footer and title lookups", "[core][table]")
{
    Fixture fixture(8, 4);
    Table& table = fixture.table();
    CHECK(table.headerRows() == 1);
    CHECK(table.footerRows() == 0);
    CHECK(table.bodyRowCount() == 7);

    table.options.footerRows = 2;
    fixture.model.setTableOptions(fixture.tableId, table.options);
    CHECK(table.footerRows() == 2);
    CHECK(table.bodyRowCount() == 5);

    // Row 0 is the header row. Its cells are written like any other cell...
    fixture.model.cellAtPos(fixture.tableId, 0, 2).value = CellValue::text("单价");
    fixture.model.cellAtPos(fixture.tableId, 0, 3).value = CellValue::number(2026);
    CHECK(table.hasCell(0, 2));
    CHECK(table.valueAt(0, 2).text() == "单价");
    CHECK(table.columnByTitle("单价") == table.colIdAt(2));
    CHECK(table.columnByTitle("missing") == kInvalidId);
    CHECK(table.columnTitle(2) == "单价");
    CHECK(table.columnTitle(3) == "2026");
    CHECK(table.columnTitle(1).empty());
    CHECK(table.isHeaderRow(table.rowIdAt(0)));
    // ... but they are not data: each column keeps its own, and the header row
    // itself holds no cells, so walking the row cells walks the data only.
    CHECK(table.cols[2].header.value.text() == "单价");
    CHECK(table.rows.front().cells.empty());
    CHECK(table.cell(table.rowIdAt(0), table.colIdAt(3)) == &table.cols[3].header);
    CHECK(table.cell(table.rowIdAt(1), table.colIdAt(2)) == nullptr);
    CHECK(table.lastUsedRow() == -1); // nothing but titles so far

    // Style and format of a header cell travel with it.
    CellStyle bold;
    bold.bold = true;
    const std::int32_t style = fixture.model.internStyle(bold);
    fixture.model.setCellStyle(fixture.tableId, table.rowIdAt(0), table.colIdAt(2), style);
    CHECK(table.cols[2].header.styleId == style);
    CHECK(table.cell(table.rowIdAt(0), table.colIdAt(2)) != nullptr);
    fixture.model.eraseCell(fixture.tableId, table.rowIdAt(0), table.colIdAt(2));
    CHECK(table.cols[2].header.isBlank());
    CHECK(table.columnTitle(2).empty());
    CHECK_FALSE(table.hasCell(0, 2));

    // The header row is always shown, whatever asks otherwise.
    fixture.model.setRowHidden(fixture.tableId, 0, true);
    CHECK_FALSE(table.isRowHidden(0));
    fixture.model.setRowHidden(fixture.tableId, 1, true);
    CHECK(table.isRowHidden(1));

    // Bands are clamped to the actual size; the header row stays what it is.
    table.options.footerRows = 5;
    fixture.model.setTableOptions(fixture.tableId, table.options);
    fixture.model.removeRows(fixture.tableId, 0, 6);
    CHECK(table.rowCount() == 2);
    CHECK(table.headerRows() == 1);
    CHECK(table.footerRows() == 1);
    CHECK(table.bodyRowCount() == 0);
}

TEST_CASE("Table removal drops merged ranges that lose rows or columns", "[core][table]")
{
    Fixture fixture;
    Table& table = fixture.table();
    REQUIRE(fixture.model.mergeCells(fixture.tableId, 2, 1, 3, 2));
    REQUIRE(table.mergedRanges.size() == 1);
    CHECK(table.mergedRangeAt(3, 2) != nullptr);
    CHECK(table.mergedRangeAt(4, 2) == nullptr);

    fixture.model.removeColumns(fixture.tableId, 2, 1);
    CHECK(table.mergedRanges.empty());
    CHECK(fixture.table().colCount() == 4);
}

TEST_CASE("Document keeps object names unique per sheet", "[core][document]")
{
    Fixture fixture;
    Sheet& sheet = *fixture.model.sheetById(fixture.sheetId);
    const Table& first = fixture.table();

    Table& second = fixture.model.addTable(fixture.sheetId, "Data", 500.0, 100.0, 2, 2);
    CHECK(second.name() == "Data 2");
    CHECK_FALSE(fixture.model.renameObject(second.id(), "Data"));
    CHECK(fixture.model.renameObject(second.id(), "收入表"));
    CHECK(second.name() == "收入表");
    CHECK_FALSE(fixture.model.renameObject(second.id(), "a::b"));
    CHECK_FALSE(fixture.model.renameObject(second.id(), " lead"));

    // Default names count up per type.
    auto& text = fixture.model.addObject(std::make_unique<TextBox>(kInvalidId, fixture.sheetId, ""));
    auto& chart = fixture.model.addObject(std::make_unique<Chart>(kInvalidId, fixture.sheetId, ""));
    CHECK(text.name() == "文本框");
    CHECK(chart.name() == "图表");
    CHECK(first.name() == "Data");

    // Another sheet may reuse the name.
    Sheet& other = fixture.model.addSheet("第二页");
    Table& third = fixture.model.addTable(other.id, "Data", 0.0, 0.0, 2, 2);
    CHECK(third.name() == "Data");
    CHECK(fixture.model.gridByQualifiedPath("第二页", "Data") == &third);
    CHECK(fixture.model.gridByName(fixture.sheetId, "Data") == &first);
    (void)sheet;
}

TEST_CASE("Document sheets are ordered, renamed and protected", "[core][document]")
{
    Fixture fixture;
    REQUIRE(fixture.model.sheets().size() == 1);
    const EntityId first = fixture.model.sheets().front().id;

    const EntityId second = fixture.model.addSheet().id;
    const EntityId third = fixture.model.addSheet("第三页").id;
    CHECK(fixture.model.sheets()[1].name == "工作表");
    CHECK(fixture.model.sheetById(second)->name == "工作表");
    (void)second;

    REQUIRE(fixture.model.moveSheet(third, 0));
    CHECK(fixture.model.sheets().front().id == third);
    CHECK(fixture.model.sheets()[0].orderKey < fixture.model.sheets()[1].orderKey);

    CHECK(fixture.model.renameSheet(third, "总览"));
    CHECK_FALSE(fixture.model.renameSheet(third, "a::b")); // "::" would break references
    CHECK_FALSE(fixture.model.renameSheet(first, "总览")); // duplicate
    CHECK_FALSE(fixture.model.renameSheet(first, ""));

    CHECK(fixture.model.removeSheet(third));
    CHECK(fixture.model.sheets().size() == 2);
    CHECK(fixture.model.removeSheet(first));
    CHECK_FALSE(fixture.model.removeSheet(fixture.model.sheets().front().id)); // the last one stays
    REQUIRE(fixture.model.sheets().size() == 1);
}

TEST_CASE("Document z-order and removal emit events", "[core][document]")
{
    Fixture fixture;
    auto& a = fixture.model.addObject(std::make_unique<Shape>(kInvalidId, fixture.sheetId, "A"));
    auto& b = fixture.model.addObject(std::make_unique<Shape>(kInvalidId, fixture.sheetId, "B"));
    const Sheet& sheet = *fixture.model.sheetById(fixture.sheetId);
    REQUIRE(sheet.objects.size() == 4); // the starter table, "Data", A and B
    CHECK(a.zIndex() < b.zIndex());

    REQUIRE(fixture.model.bringToFront(a.id()));
    CHECK(sheet.objects.back()->id() == a.id());
    REQUIRE(fixture.model.sendToBack(a.id()));
    CHECK(sheet.objects.front()->id() == a.id());
    REQUIRE(fixture.model.bringForward(a.id()));
    CHECK(sheet.objects[1]->id() == a.id());
    REQUIRE(fixture.model.sendBackward(a.id()));
    CHECK_FALSE(fixture.model.sendBackward(a.id()));

    fixture.events.clear();
    fixture.model.setObjectBounds(a.id(), Rect{10.0, 20.0, 300.0, 120.0});
    REQUIRE(fixture.events.events.size() == 1);
    CHECK(fixture.events.events.front().kind == DocumentChangeEvent::Kind::ObjectChanged);
    CHECK(a.bounds() == Rect{10.0, 20.0, 300.0, 120.0});

    const EntityId bId = b.id();
    REQUIRE(fixture.model.removeObject(bId));
    CHECK(fixture.model.objectById(bId) == nullptr);
    CHECK(fixture.events.events.back().kind == DocumentChangeEvent::Kind::ObjectRemoved);
    CHECK_FALSE(fixture.model.removeObject(bId));
}

TEST_CASE("Document table bounds follow visible rows and columns", "[core][document]")
{
    Fixture fixture(4, 3);
    Table& table = fixture.table();
    CHECK(table.width() == Catch::Approx(3 * table.options.defaultColWidth));
    CHECK(table.height() == Catch::Approx(4 * table.options.defaultRowHeight));

    fixture.model.setRowHeight(fixture.tableId, 0, 40.0);
    CHECK(table.height() == Catch::Approx(40.0 + 3 * table.options.defaultRowHeight));
    fixture.model.setColumnHidden(fixture.tableId, 1, true);
    CHECK(table.width() == Catch::Approx(2 * table.options.defaultColWidth));
    fixture.model.insertRows(fixture.tableId, 4, 2);
    CHECK(table.height() == Catch::Approx(40.0 + 5 * table.options.defaultRowHeight));
}

TEST_CASE("Document merge rules protect header and footer bands", "[core][document]")
{
    Fixture fixture(6, 4);
    Table& table = fixture.table();
    table.options.footerRows = 1;
    fixture.model.setTableOptions(fixture.tableId, table.options);

    CHECK_FALSE(fixture.model.mergeCells(fixture.tableId, 0, 1, 1, 1)); // header -> body
    CHECK_FALSE(fixture.model.mergeCells(fixture.tableId, 4, 1, 5, 1)); // body -> footer
    CHECK_FALSE(fixture.model.mergeCells(fixture.tableId, 2, 1, 2, 1)); // single cell

    REQUIRE(fixture.model.mergeCells(fixture.tableId, 1, 1, 2, 2));
    REQUIRE(fixture.model.mergeCells(fixture.tableId, 1, 1, 2, 2)); // merging again replaces the block
    CHECK(table.mergedRanges.size() == 1);
    // A new block that touches the existing one absorbs it.
    REQUIRE(fixture.model.mergeCells(fixture.tableId, 2, 2, 3, 3));
    CHECK(table.mergedRanges.size() == 1);
    CHECK(table.mergedRangeAt(3, 3) != nullptr);
    CHECK(table.mergedRangeAt(1, 1) == nullptr);

    fixture.model.unmergeCells(fixture.tableId, 3, 3);
    CHECK(table.mergedRanges.empty());

    // There are no header columns: cells of the first column merge with
    // their neighbours like any others.
    REQUIRE(fixture.model.mergeCells(fixture.tableId, 2, 0, 2, 1));
    CHECK(table.mergedRanges.size() == 1);
    // The header row is one band of its own: its cells merge among themselves.
    REQUIRE(fixture.model.mergeCells(fixture.tableId, 0, 0, 0, 1));
    CHECK(table.mergedRanges.size() == 2);
    CHECK_FALSE(fixture.model.mergeCells(fixture.tableId, 0, 2, 1, 2)); // header -> body
}

TEST_CASE("Document ids are never reused and clones are deep", "[core][document]")
{
    Fixture fixture(3, 2);
    Table& table = fixture.table();
    fixture.model.cellAtPos(fixture.tableId, 1, 1).value = CellValue::number(7.0);
    const EntityId lastId = fixture.model.allocId();

    DocumentModel reloaded;
    reloaded.adoptSheet(1, "s");
    reloaded.reserveId(lastId);
    CHECK(reloaded.allocId() == lastId + 1);

    auto clone = table.clone();
    REQUIRE(clone != nullptr);
    auto* copy = dynamic_cast<Table*>(clone.get());
    REQUIRE(copy != nullptr);
    CHECK(copy->rowCount() == table.rowCount());
    CHECK(copy->valueAt(1, 1).number() == 7.0);
    CHECK(copy->rowPos(table.rowIdAt(2)) == 2);
    copy->cellOrCreate(copy->rowIdAt(1), copy->colIdAt(1)).value = CellValue::number(9.0);
    CHECK(table.valueAt(1, 1).number() == 7.0); // independent

    Chart chart(kInvalidId, fixture.sheetId, "c");
    chart.title = "趋势";
    auto chartCopy = chart.clone();
    CHECK(dynamic_cast<Chart*>(chartCopy.get())->title == "趋势");
}

TEST_CASE("Document settings and metadata round-trip", "[core][document]")
{
    Fixture fixture;
    DocumentSettings settings = fixture.model.settings();
    settings.title = "2026年度预算";
    settings.autoRecalc = false;
    settings.jsTimeoutMs = 500;
    settings.activeSheetId = fixture.sheetId;
    fixture.model.setSettings(settings);
    CHECK(fixture.model.settings() == settings);
    CHECK(fixture.model.meta("title") == "2026年度预算");
    CHECK_FALSE(fixture.model.meta("doc_uuid").empty());

    // metaItems() lists what is set, in key order, without empty values.
    fixture.model.setMeta("zeta", "1");
    fixture.model.setMeta("alpha", "");
    std::vector<std::string> keys;
    for (const auto& [key, value] : fixture.model.metaItems()) {
        CHECK_FALSE(value.empty());
        keys.push_back(key);
    }
    CHECK(std::is_sorted(keys.begin(), keys.end()));
    CHECK(std::find(keys.begin(), keys.end(), "zeta") != keys.end());
    CHECK(std::find(keys.begin(), keys.end(), "alpha") == keys.end());

    // Custom functions and saved queries replace as a whole.
    fixture.model.setCustomFunctions(std::vector<CustomFunction>{{1, "finance_utils", "export function tax(x) { return x; }", "", true, 0}});
    REQUIRE(fixture.model.customFunctions().size() == 1);
    fixture.events.clear();
    fixture.model.setCustomFunctions(fixture.model.customFunctions());
    CHECK(fixture.events.events.empty()); // unchanged: no event

    fixture.model.setSqlQueries(std::vector<SavedSqlQuery>{{3, "top", "SELECT 1", "", true, 0}});
    CHECK(fixture.model.sqlQueries().front().name == "top");
}

TEST_CASE("Query tables act as grids with positional ids", "[core][document]")
{
    Fixture fixture;
    auto& query = fixture.model.addObject(std::make_unique<QueryTable>(kInvalidId, fixture.sheetId, "汇总"));
    query.sqlText = "SELECT 1";

    QueryResult result;
    result.columns = {"部门", "金额"};
    result.rows = {{CellValue::text("研发"), CellValue::number(120.0)}, {CellValue::text("市场"), CellValue::number(80.0)}};
    fixture.model.setQueryResult(query.id(), result);

    REQUIRE(query.rowCount() == 3); // header + 2 data rows
    CHECK(query.colCount() == 2);
    CHECK(query.headerRows() == 1);
    CHECK(query.isQueryTable());
    CHECK(query.valueAt(0, 0).text() == "部门");
    CHECK(query.valueAt(1, 1).number() == 120.0);
    CHECK(query.valueAt(2, 1).number() == 80.0);
    CHECK(query.rowPos(3) == 2);
    CHECK(query.rowPos(4) == -1);
    CHECK(query.rowIdAt(2) == 3);
    CHECK(query.colIdAt(0) == 1);
    CHECK(query.colPos(2) == 1);
    CHECK(query.width() == Catch::Approx(2 * query.defaultColWidth));
    CHECK(query.lastError.empty());

    query.setColumnWidth(0, 180.0);
    query.setColumnHidden(1, true);
    query.setColumnFormat(0, Json::parse(R"({"kind":"currency","decimals":2})").value());
    fixture.model.refreshQueryTableCache(query.id());
    CHECK(query.isColHidden(1));
    CHECK(query.width() == Catch::Approx(180.0));
    CHECK(query.columnFormat(0)["kind"].toString() == "currency");
    CHECK(query.formatIdAt(1, 0) == 0); // the format is not interned in the pool yet

    const auto json = result.toJson();
    const auto back = QueryResult::fromJson(json);
    REQUIRE(back.rows.size() == 2);
    CHECK(back.columns == result.columns);
    CHECK(back.rows[0][0].text() == "研发");
    CHECK(back.rows[1][1].number() == 80.0);
}
