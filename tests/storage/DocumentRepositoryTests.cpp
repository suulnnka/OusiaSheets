#include <catch2/catch_all.hpp>

#include "core/crypto/Sha256.h"
#include "core/json/Json.h"
#include "core/model/Chart.h"
#include "core/model/Document.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "core/util/Clock.h"
#include "storage/DocumentRepository.h"

#include "TestHelpers.h"

#include <sys/wait.h>

#include <cstdio>
#include <memory>
#include <string>

using namespace ousia;
using namespace ousia::core;
using namespace ousia::storage;
using namespace storage_tests;

namespace {

// ---- rich document builder -----------------------------------------------------------------

struct RichDoc {
    core::DocumentModel model;
    core::DocumentChangeEventCollector events;
    EntityId sheet1 = 0;
    EntityId sheet2 = 0;
    EntityId tableA = 0;
    EntityId chart = 0;
    EntityId queryTable = 0;
    EntityId textbox = 0;
    EntityId shape = 0;
    EntityId image = 0;
    std::int32_t boldStyle = 0;
    std::int32_t currencyFormat = 0;
    std::int32_t percentFormat = 0;
    std::string imageBytes;
    std::string imageSha;
    // The two formula columns of table A and what they hold.
    EntityId formulaCol = 0;
    EntityId failingCol = 0;
    std::string formulaIr;
    std::string failingIr;

    RichDoc()
    {
        model.setEventSink(&events);
        model.resetToNew();
        events.clear();
        sheet1 = model.sheets().front().id;
        sheet2 = model.addSheet("数据").id;
        events.clear();
    }
};

// Builds a document that exercises every table of the schema. RichDoc is
// immovable (DocumentModel is), so the builder fills it in place.
void buildRichDocument(RichDoc& doc)
{
    core::DocumentModel& model = doc.model;

    // Pools: two styles, two formats.
    core::CellStyle bold;
    bold.bold = true;
    bold.bgColor = "#FFF4CC";
    doc.boldStyle = model.internStyle(bold);
    core::FormatOptions currencyOptions;
    currencyOptions.decimals = 2;
    currencyOptions.currencyCode = "CNY";
    doc.currencyFormat = model.internFormat(core::CellFormat::of(core::FormatKind::Currency, currencyOptions));
    core::FormatOptions percentOptions;
    percentOptions.decimals = 1;
    percentOptions.thousandsSep = false;
    doc.percentFormat = model.internFormat(core::CellFormat::of(core::FormatKind::Percent, percentOptions));

    // Table A: the header row, a footer row, every literal value type, two
    // formula columns.
    auto& table = model.addTable(doc.sheet1, "预算", 40.0, 60.0, 8, 6);
    doc.tableA = table.id();
    core::Table::Options options;
    options.footerRows = 1;
    options.freezeHeaderRows = true;
    options.showTitle = false;
    options.alternatingRows = false;
    options.defaultRowHeight = 24.0;
    options.defaultColWidth = 96.0;
    options.theme.titleColor = "#101010";
    options.theme.headerFill = "#0A0A0A";
    options.theme.alternatingFill = "#EEDDCC";
    options.theme.showVerticalGrid = false;
    model.setTableOptions(doc.tableA, options);
    model.setSortRules(doc.tableA, R"([{"col":"amount","ascending":false}])");
    model.setFilterRules(doc.tableA, R"([{"col":"amount","op":"gt","value":10}])");

    const auto setCell = [&](int rowPos, int colPos, core::CellValue value) {
        table.cellOrCreate(table.rowIdAt(rowPos), table.colIdAt(colPos)).value = std::move(value);
    };
    // The header row (row 0): the column titles. Written like any cell, they
    // are kept apart from the data, one per column.
    setCell(0, 0, core::CellValue::text("项目"));
    setCell(0, 1, core::CellValue::text("数量"));
    setCell(0, 2, core::CellValue::text("单价"));
    setCell(0, 3, core::CellValue::text("小计"));
    setCell(0, 4, core::CellValue::text("税额"));
    setCell(0, 5, core::CellValue::text("校验"));
    setCell(1, 0, core::CellValue::text("分类"));
    // Body row 2: strings and numbers.
    setCell(2, 0, core::CellValue::text("文具"));
    setCell(2, 1, core::CellValue::text("铅笔"));
    setCell(2, 2, core::CellValue::number(10));
    setCell(2, 3, core::CellValue::number(15.5));
    // Body row 3: boolean, date-time, duration, styled number.
    setCell(3, 0, core::CellValue::text("办公"));
    setCell(3, 1, core::CellValue::boolean(true));
    setCell(3, 2, core::CellValue::dateTime(1700000000000LL));
    setCell(3, 3, core::CellValue::durationMs(5400000));
    // Body row 4: JSON literal, numbers.
    setCell(4, 0, core::CellValue::text("杂项"));
    setCell(4, 1, core::CellValue::json(R"({"tag":"mix","count":3})"));
    setCell(4, 2, core::CellValue::number(-7.25));
    setCell(4, 3, core::CellValue::number(0.5));
    // Body row 5: a literal error.
    setCell(5, 0, core::CellValue::error(core::ErrorCode::DivByZero, "division by zero"));

    // Two formula columns (doc 04 section 2.1): the column carries the source
    // and the compiled references, its data rows the computed results —
    // numbers in one, an error in the other. The header cell of a formula
    // column is its title, untouched by the formula. The footer row holds a
    // static label, as footer rows take no formula.
    doc.formulaCol = table.colIdAt(4);
    doc.failingCol = table.colIdAt(5);
    doc.formulaIr = R"({"version":2,"mode":"expr","template":"__C(0) * 0.1","refs":[{"slot":0,"kind":"col_rel","table_id":)"
        + std::to_string(doc.tableA) + R"(,"col_id":)" + std::to_string(table.colIdAt(3)) + R"(,"row_delta":0,"use_header_name":true}]})";
    doc.failingIr = R"({"version":2,"mode":"expr","template":"1 / 0","refs":[]})";
    model.setColumnFormula(doc.tableA, doc.formulaCol, "小计 * 0.1", doc.formulaIr);
    model.setColumnFormula(doc.tableA, doc.failingCol, "1 / 0", doc.failingIr);
    for (int row = 2; row <= 6; ++row) {
        setCell(row, 4, core::CellValue::number(1.5 * (row - 1)));
        setCell(row, 5, core::CellValue::error(core::ErrorCode::DivByZero, "division by zero"));
    }
    setCell(7, 4, core::CellValue::text("合计"));

    // Styles and formats on cells, rows and columns.
    {
        core::Cell& styled = table.cellOrCreate(table.rowIdAt(3), table.colIdAt(3));
        styled.styleId = doc.boldStyle;
        styled.formatId = doc.currencyFormat;
    }
    model.setCellFormat(doc.tableA, table.rowIdAt(2), table.colIdAt(3), doc.percentFormat);
    // A header cell has a style and a format of its own.
    model.setCellStyle(doc.tableA, table.rowIdAt(0), table.colIdAt(1), doc.boldStyle);
    model.setCellFormat(doc.tableA, table.rowIdAt(0), table.colIdAt(2), doc.currencyFormat);
    model.setRowHeight(doc.tableA, 3, 44.0);
    model.setRowHidden(doc.tableA, 4, true);
    model.setRowFilteredOut(doc.tableA, 5, true);
    model.setRowStyle(doc.tableA, 6, doc.boldStyle);
    model.setColumnWidth(doc.tableA, 2, 88.5);
    model.setColumnHidden(doc.tableA, 3, true);
    model.setColumnStyle(doc.tableA, 1, doc.boldStyle);

    // Merged range inside the body.
    REQUIRE(model.mergeCells(doc.tableA, 2, 1, 2, 2));

    // Conditional highlighting rule bound to row/column ids.
    core::Json rules = core::Json::array();
    core::Json rule = core::Json::object();
    rule["id"] = static_cast<std::int64_t>(4321);
    model.reserveId(4321);
    core::Json scope = core::Json::object();
    core::Json scopeRows = core::Json::array();
    scopeRows.push_back(core::Json(static_cast<std::int64_t>(table.rowIdAt(3))));
    scope["rows"] = std::move(scopeRows);
    core::Json scopeCols = core::Json::array();
    scopeCols.push_back(core::Json(static_cast<std::int64_t>(table.colIdAt(3))));
    scope["cols"] = std::move(scopeCols);
    rule["scope"] = std::move(scope);
    rule["priority"] = static_cast<std::int64_t>(2);
    rule["kind"] = "gt";
    rule["expr"] = "100";
    rule["styleId"] = static_cast<std::int64_t>(doc.boldStyle);
    rule["enabled"] = true;
    rules.push_back(std::move(rule));
    model.setConditionalRules(doc.tableA, rules.dump());

    // Chart bound to the table's numeric region.
    auto chartObject = std::make_unique<core::Chart>(kInvalidId, doc.sheet1, "预算图表");
    chartObject->chartType = core::Chart::kBar;
    chartObject->title = "支出分布";
    chartObject->configJson = R"({"legend":true,"palette":["#2F7CF6"]})";
    core::ChartSource source;
    source.tableId = doc.tableA;
    source.startRowId = table.rowIdAt(1);
    source.endRowId = table.rowIdAt(4);
    source.startColId = table.colIdAt(1);
    source.endColId = table.colIdAt(3);
    source.namesInFirstRow = true;
    source.categoriesInFirstCol = false;
    setChartSource(*chartObject, source);
    chartObject->setBounds(Rect{300.0, 40.0, 400.0, 300.0});
    chartObject->setRotation(5.0);
    doc.chart = model.addObject(std::move(chartObject)).id();

    // Text box and shape (payload_json objects).
    auto box = std::make_unique<core::TextBox>(kInvalidId, doc.sheet1, "备注");
    box->text = "请注意预算上限";
    box->fontFamily = "Inter";
    box->fontSize = 14.5;
    box->bold = true;
    box->italic = false;
    box->color = "#CC2222";
    box->alignment = "center";
    box->wrap = false;
    doc.textbox = model.addObject(std::move(box)).id();

    auto arrow = std::make_unique<core::Shape>(kInvalidId, doc.sheet2, "箭头");
    arrow->shapeKind = "arrow";
    arrow->fillColor = "#123456";
    arrow->strokeColor = "#654321";
    arrow->strokeWidth = 2.5;
    arrow->cornerRadius = 4.0;
    arrow->text = "方向";
    arrow->textColor = "#FFFFFF";
    arrow->fontSize = 11.0;
    arrow->bold = false;
    doc.shape = model.addObject(std::move(arrow)).id();

    // Saved SQL query + query table with a cached result.
    core::SavedSqlQuery query;
    query.id = 501;
    query.name = "库存查询";
    query.sqlText = "SELECT * FROM inventory";
    query.description = "本月库存";
    query.autoRefresh = false;
    query.updatedAt = 1234567890;
    model.reserveId(501);
    model.setSqlQueries({query});

    auto qt = std::make_unique<core::QueryTable>(kInvalidId, doc.sheet2, "库存表");
    qt->queryId = 501;
    qt->sqlText = "SELECT * FROM inventory";
    qt->autoRefresh = false;
    qt->showTitle = false;
    qt->alternatingRows = false;
    qt->themeJson = core::tableThemeToJson(options.theme).dump();
    // "format" is a canonical flat CellFormat JSON (options at top level).
    qt->columnFormatsJson =
        R"({"金额":{"width":140,"hidden":false,"format":{"kind":"currency","decimals":2}},)"
        R"("名称":{"width":180,"hidden":true}})";
    core::QueryResult result;
    result.columns = {"编号", "名称", "金额"};
    result.rows.push_back({core::CellValue::number(1), core::CellValue::text("办公"),
        core::CellValue::number(12.5)});
    result.rows.push_back({core::CellValue::number(2), core::CellValue::text("差旅"),
        core::CellValue::boolean(true)});
    result.rows.push_back({core::CellValue::number(3), core::CellValue::dateTime(1700000000000LL),
        core::CellValue::durationMs(7200000)});
    qt->setResult(std::move(result));
    qt->refreshColumnCache(model.formats());
    qt->lastRunAt = 1700000050000LL;
    doc.queryTable = model.addObject(std::move(qt)).id();

    // Image: the model carries the content hash; the bytes live in media_assets.
    doc.imageBytes = std::string("pretend-PNG-\x00\xff-bytes", 18);
    doc.imageSha = core::Sha256::hex(doc.imageBytes);
    auto picture = std::make_unique<core::Image>(kInvalidId, doc.sheet2, "图标");
    picture->sha256 = doc.imageSha;
    picture->mimeType = "image/png";
    doc.image = model.addObject(std::move(picture)).id();

    // Custom JS functions.
    core::CustomFunction tax;
    tax.id = 901;
    tax.name = "tax";
    tax.code = "export function tax(x){return x*0.13;}";
    tax.description = "增值税";
    tax.enabled = true;
    tax.updatedAt = 999;
    core::CustomFunction discount;
    discount.id = 902;
    discount.name = "discount";
    discount.code = "export function discount(x){return x*0.9;}";
    discount.enabled = false;
    discount.updatedAt = 1000;
    model.reserveId(901);
    model.reserveId(902);
    model.setCustomFunctions({tax, discount});

    // Sheet appearance and views.
    model.setSheetAppearance(doc.sheet2, "#101020", true);
    model.setSheetView(doc.sheet1, 1.25, 10.5, -3.25);

    // Document metadata.
    model.setMeta("title", "家庭预算");
    model.setMeta("recalc_mode", "manual");
    model.setMeta("active_sheet_id", std::to_string(doc.sheet1));
    model.setMeta("custom.theme", "ink");
    doc.events.clear();
}

// ---- round trip comparison helpers ----------------------------------------------------------

// A cell holds a value, a style, a format and a control: a formula is a
// property of its column and is compared with the columns.
void requireSameCell(const core::Cell& original, const core::Cell& loaded)
{
    CHECK(original.value == loaded.value);
    CHECK(original.styleId == loaded.styleId);
    CHECK(original.formatId == loaded.formatId);
    CHECK(original.controlJson == loaded.controlJson);
}

void requireSameTable(const core::Table& original, const core::Table& loaded)
{
    CHECK(loaded.id() == original.id());
    CHECK(loaded.name() == original.name());
    CHECK(loaded.options == original.options);
    CHECK(loaded.sortRulesJson == original.sortRulesJson);
    CHECK(loaded.filterRulesJson == original.filterRulesJson);
    REQUIRE(loaded.rows.size() == original.rows.size());
    for (std::size_t i = 0; i < original.rows.size(); ++i) {
        const core::Table::Row& a = original.rows[i];
        const core::Table::Row& b = loaded.rows[i];
        CHECK(a.id == b.id);
        CHECK(a.orderKey == b.orderKey);
        CHECK(a.height == b.height);
        CHECK(a.hidden == b.hidden);
        CHECK(a.filteredOut == b.filteredOut);
        CHECK(a.styleId == b.styleId);
        REQUIRE(a.cells.size() == b.cells.size());
        for (const auto& [colId, cell] : a.cells) {
            const auto it = b.cells.find(colId);
            REQUIRE(it != b.cells.end());
            requireSameCell(cell, it->second);
        }
    }
    REQUIRE(loaded.cols.size() == original.cols.size());
    for (std::size_t i = 0; i < original.cols.size(); ++i) {
        const core::Table::Column& a = original.cols[i];
        const core::Table::Column& b = loaded.cols[i];
        CHECK(a.id == b.id);
        CHECK(a.orderKey == b.orderKey);
        CHECK(a.width == b.width);
        CHECK(a.hidden == b.hidden);
        CHECK(a.styleId == b.styleId);
        // A formula column stays one: source and compiled references.
        CHECK(a.formulaSource == b.formulaSource);
        CHECK(a.formulaIr == b.formulaIr);
        // Its header cell is the column's own.
        requireSameCell(a.header, b.header);
    }
    REQUIRE(loaded.mergedRanges.size() == original.mergedRanges.size());
    for (std::size_t i = 0; i < original.mergedRanges.size(); ++i) {
        CHECK(loaded.mergedRanges[i] == original.mergedRanges[i]);
    }
}

} // namespace

TEST_CASE("create and open round trip a rich document", "[storage][repository]")
{
    TempDir dir("rich-roundtrip");
    const auto file = dir.file("doc.ousia");
    RichDoc doc;
    buildRichDocument(doc);

    {
        SqliteDocumentRepository repo;
        REQUIRE_OK(repo.create(file, doc.model));
        REQUIRE(repo.isOpen());
        // The embedded picture bytes are stored content-addressed.
        std::string sha;
        REQUIRE_OK(repo.media().put("image/png", doc.imageBytes, 32, 16, sha));
        CHECK(sha == doc.imageSha);
        REQUIRE_OK(repo.close());
        // A normally closed document leaves a single tidy file.
        CHECK(std::filesystem::exists(file));
        CHECK_FALSE(std::filesystem::exists(dir.file("doc.ousia-wal")));
        CHECK_FALSE(std::filesystem::exists(dir.file("doc.ousia-shm")));
    }

    core::DocumentModel loaded;
    core::DocumentChangeEventCollector loadedEvents;
    loaded.setEventSink(&loadedEvents);
    std::string log;
    {
        SqliteDocumentRepository repo;
        REQUIRE_OK(repo.open(file, loaded, &log));
        CHECK(log.find("schema is current") != std::string::npos);
    }

    // Adoption preserves database row ids and reserves them.
    EntityId fresh = loaded.allocId();
    CHECK(fresh > 4321); // higher than every stored id (rules, functions, ...)
    CHECK(loaded.sheets().size() == 2);
    CHECK(loaded.sheetById(doc.sheet1) != nullptr);
    CHECK(loaded.sheetById(doc.sheet2) != nullptr);

    // Exactly one event reaches the restored observer.
    REQUIRE(loadedEvents.events.size() == 1);
    CHECK(loadedEvents.events.front().kind == core::DocumentChangeEvent::Kind::DocumentReloaded);

    // Sheets.
    const core::Sheet* sheet1 = loaded.sheetById(doc.sheet1);
    const core::Sheet* sheet2 = loaded.sheetById(doc.sheet2);
    REQUIRE(sheet1 != nullptr);
    REQUIRE(sheet2 != nullptr);
    CHECK(sheet1->name == "概览");
    CHECK(sheet2->name == "数据");
    CHECK(sheet1->zoom == 1.25);
    CHECK(sheet1->scrollX == 10.5);
    CHECK(sheet1->scrollY == -3.25);
    CHECK(sheet2->bgColor == "#101020");
    CHECK(sheet2->showGrid);

    // Pools keep their database ids.
    CHECK(loaded.styles().find(doc.boldStyle) != nullptr);
    CHECK(*loaded.styles().find(doc.boldStyle) == *doc.model.styles().find(doc.boldStyle));
    CHECK(loaded.formats().find(doc.currencyFormat) != nullptr);
    CHECK(loaded.formats().find(doc.percentFormat) != nullptr);
    CHECK(loaded.formats().maxId() >= doc.percentFormat);

    // Table content.
    const auto* table = loaded.objectById<core::Table>(doc.tableA);
    REQUIRE(table != nullptr);
    requireSameTable(*doc.model.tableById(doc.tableA), *table);
    // The header row is row 0, and its cells belong to the columns.
    CHECK(table->headerRows() == 1);
    CHECK(table->isHeaderRow(table->rowIdAt(0)));
    CHECK(table->rows.front().cells.empty());
    CHECK(table->columnTitle(1) == "数量");
    CHECK(table->columnByTitle("单价") == table->colIdAt(2));
    CHECK(table->cols[1].header.styleId == doc.boldStyle);
    CHECK(table->cols[2].header.formatId == doc.currencyFormat);
    CHECK(table->cols[0].header.styleId == 0); // a title without a style
    CHECK(table->valueAt(0, 5).text() == "校验");

    // Conditional rules are reassembled row by row.
    const auto parsedRules = core::Json::parse(table->conditionalRulesJson);
    REQUIRE(parsedRules.has_value());
    REQUIRE(parsedRules->isArray());
    REQUIRE(parsedRules->size() == 1);
    const core::Json& rule = (*parsedRules)[0];
    CHECK(rule["id"].toInt() == 4321);
    CHECK(rule["kind"].toString() == "gt");
    CHECK(rule["expr"].toString() == "100");
    CHECK(rule["priority"].toInt() == 2);
    CHECK(rule["styleId"].toInt() == doc.boldStyle);
    CHECK(rule["enabled"].toBool(true));
    const auto scopeRows = core::Json::toStrings(rule["scope"]["rows"].elements());
    REQUIRE(scopeRows.size() == 1);
    CHECK(scopeRows.front() == std::to_string(doc.model.tableById(doc.tableA)->rowIdAt(3)));

    // Objects and their z-order (sheet1 also holds the starter table of
    // resetToNew, which stays below everything added afterwards).
    REQUIRE(sheet1->objects.size() == 4);
    CHECK(sheet1->objects[0]->id() != doc.tableA); // starter table, z 0
    CHECK(sheet1->objects[1]->id() == doc.tableA);
    CHECK(sheet1->objects[2]->id() == doc.chart);
    CHECK(sheet1->objects[3]->id() == doc.textbox);
    REQUIRE(sheet2->objects.size() == 3); // shape, query table, image

    const auto* chart = loaded.objectById<core::Chart>(doc.chart);
    REQUIRE(chart != nullptr);
    CHECK(chart->chartType == core::Chart::kBar);
    CHECK(chart->title == "支出分布");
    CHECK(chart->configJson == R"({"legend":true,"palette":["#2F7CF6"]})");
    const auto chartSource = core::chartSource(*chart);
    REQUIRE(chartSource.has_value());
    CHECK(chartSource->tableId == doc.tableA);
    CHECK(chartSource->startRowId == doc.model.tableById(doc.tableA)->rowIdAt(1));
    CHECK(chartSource->endRowId == doc.model.tableById(doc.tableA)->rowIdAt(4));
    CHECK(chartSource->namesInFirstRow);
    CHECK_FALSE(chartSource->categoriesInFirstCol);

    const auto* box = loaded.objectById<core::TextBox>(doc.textbox);
    REQUIRE(box != nullptr);
    CHECK(box->text == "请注意预算上限");
    CHECK(box->fontSize == 14.5);
    CHECK(box->color == "#CC2222");
    CHECK(box->alignment == "center");
    CHECK_FALSE(box->wrap);

    const auto* arrow = loaded.objectById<core::Shape>(doc.shape);
    REQUIRE(arrow != nullptr);
    CHECK(arrow->shapeKind == "arrow");
    CHECK(arrow->strokeWidth == 2.5);
    CHECK(arrow->cornerRadius == 4.0);
    CHECK(arrow->textColor == "#FFFFFF");

    const auto* picture = loaded.objectById<core::Image>(doc.image);
    REQUIRE(picture != nullptr);
    CHECK(picture->sha256 == doc.imageSha);
    CHECK(picture->mimeType == "image/png");

    // Query table with cached result and derived column cache.
    const auto* qt = loaded.objectById<core::QueryTable>(doc.queryTable);
    REQUIRE(qt != nullptr);
    CHECK(qt->queryId == 501);
    CHECK(qt->sqlText == "SELECT * FROM inventory");
    CHECK_FALSE(qt->autoRefresh);
    CHECK_FALSE(qt->showTitle);
    CHECK(qt->lastRunAt == 1700000050000LL);
    REQUIRE(qt->result.columns.size() == 3);
    CHECK(qt->result.columns[2] == "金额");
    REQUIRE(qt->result.rows.size() == 3);
    CHECK(qt->result.rows[0][2] == core::CellValue::number(12.5));
    CHECK(qt->result.rows[1][2] == core::CellValue::boolean(true));
    // QueryResult serialises date-times as ISO strings (canonical form).
    CHECK(qt->result.rows[2][1] == core::CellValue::text(core::formatIsoTimestamp(1700000000000LL)));
    REQUIRE(qt->colWidths.size() == 3);
    CHECK(qt->colWidths[1].value == 180.0);
    CHECK(qt->colWidths[1].hidden);
    CHECK(qt->colWidths[2].value == 140.0);
    REQUIRE(qt->formatIds.size() == 3);
    CHECK(qt->formatIds[2] == doc.currencyFormat);
    CHECK(qt->themeJson == core::tableThemeToJson(
        doc.model.tableById(doc.tableA)->options.theme).dump());

    // Scripts, saved queries and metadata.
    REQUIRE(loaded.customFunctions().size() == 2);
    CHECK(loaded.customFunctions()[0] == doc.model.customFunctions()[0]);
    CHECK(loaded.customFunctions()[1] == doc.model.customFunctions()[1]);
    REQUIRE(loaded.sqlQueries().size() == 1);
    CHECK(loaded.sqlQueries()[0] == doc.model.sqlQueries()[0]);
    CHECK(loaded.meta("title") == "家庭预算");
    CHECK(loaded.meta("recalc_mode") == "manual");
    CHECK(loaded.meta("active_sheet_id") == std::to_string(doc.sheet1));
    CHECK(loaded.meta("custom.theme") == "ink"); // arbitrary keys are saved too
    CHECK_FALSE(loaded.meta("created_at").empty());

    // The media asset survives close/open.
    {
        SqliteDocumentRepository repo;
        REQUIRE_OK(repo.open(file, loaded));
        MediaStore::Asset asset;
        REQUIRE_OK(repo.media().get(doc.imageSha, asset));
        CHECK(asset.data == doc.imageBytes);
        CHECK(asset.width == 32);
        CHECK(asset.height == 16);
        REQUIRE_OK(repo.close());
    }
}

// ---- incremental persist ---------------------------------------------------------------------

struct PersistFixture {
    TempDir dir;
    core::DocumentModel model;
    core::DocumentChangeEventCollector events;
    SqliteDocumentRepository repo;
    EntityId sheetId = 0;
    EntityId tableId = 0;

    explicit PersistFixture(const char* name) : dir(name)
    {
        model.setEventSink(&events);
        model.resetToNew();
        events.clear();
        sheetId = model.sheets().front().id;
        tableId = model.addTable(sheetId, "Data", 10.0, 10.0, 5, 4).id();
        events.clear();
        REQUIRE_OK(repo.create(dir.file("doc.ousia"), model));
        events.clear();
    }

    void persist()
    {
        REQUIRE_OK(repo.persist(model, events.events));
        events.clear();
    }

    core::Table& table() { return *model.tableById(tableId); }
    SqliteConnection& db() { return repo.connection(); }
};

TEST_CASE("persist applies every event kind", "[storage][repository][persist]")
{
    SECTION("CellsChanged upserts and deletes sparse cell rows")
    {
        PersistFixture f("persist-cells");
        const EntityId rowId = f.table().rowIdAt(2);
        const EntityId colId = f.table().colIdAt(1);
        const std::string where =
            " WHERE table_id = " + std::to_string(f.tableId) + " AND row_id = " + std::to_string(rowId)
            + " AND col_id = " + std::to_string(colId);

        core::Cell& cell = f.model.cellAt(f.tableId, rowId, colId);
        cell.value = core::CellValue::number(123.5);
        cell.formatId = 0;
        f.persist();
        CHECK(queryInt(f.db(), ("SELECT value_type FROM cells" + where).c_str()).value_or(-1) == 1);
        CHECK(queryReal(f.db(), ("SELECT num_value FROM cells" + where).c_str()).value_or(0) == 123.5);
        CHECK(rowCount(f.db(), ("SELECT count(*) FROM cells" + where).c_str()) == 1);

        // A number round-trips through a full reload.
        core::DocumentModel loaded;
        SqliteDocumentRepository repo2;
        REQUIRE_OK(repo2.open(f.dir.file("doc.ousia"), loaded));
        const core::Cell* loadedCell = loaded.tableById(f.tableId)->cell(rowId, colId);
        REQUIRE(loadedCell != nullptr);
        CHECK(loadedCell->value == core::CellValue::number(123.5));
        REQUIRE_OK(repo2.close());

        // Clearing the cell deletes the database row.
        f.model.eraseCell(f.tableId, rowId, colId);
        f.persist();
        CHECK(rowCount(f.db(), ("SELECT count(*) FROM cells" + where).c_str()) == 0);

        // String and JSON text lives in raw_text. The header row's cell is
        // the column's own: it goes to header_cells, not to cells.
        core::Cell& textCell = f.model.cellAt(f.tableId, f.table().rowIdAt(0), f.table().colIdAt(0));
        textCell.value = core::CellValue::text("项目名");
        core::Cell& jsonCell = f.model.cellAt(f.tableId, f.table().rowIdAt(1), f.table().colIdAt(2));
        jsonCell.value = core::CellValue::json(R"({"a":1})");
        core::Cell& boolCell = f.model.cellAt(f.tableId, f.table().rowIdAt(1), f.table().colIdAt(3));
        boolCell.value = core::CellValue::boolean(true);
        f.persist();
        CHECK(queryText(f.db(),
            ("SELECT raw_text FROM header_cells WHERE table_id=" + std::to_string(f.tableId)
                + " AND col_id=" + std::to_string(f.table().colIdAt(0))).c_str()).value_or("")
            == "项目名");
        CHECK(rowCount(f.db(),
            ("SELECT count(*) FROM cells WHERE table_id=" + std::to_string(f.tableId)
                + " AND row_id=" + std::to_string(f.table().rowIdAt(0))).c_str()) == 0);
        // Clearing the header cell removes its row as well.
        f.model.eraseCell(f.tableId, f.table().rowIdAt(0), f.table().colIdAt(0));
        f.persist();
        CHECK(rowCount(f.db(), "SELECT count(*) FROM header_cells") == 0);
        CHECK(queryInt(f.db(),
            ("SELECT value_type FROM cells WHERE row_id=" + std::to_string(f.table().rowIdAt(1))
                + " AND col_id=" + std::to_string(f.table().colIdAt(3))).c_str()).value_or(-1) == 3);
        CHECK(queryReal(f.db(),
            ("SELECT num_value FROM cells WHERE row_id=" + std::to_string(f.table().rowIdAt(1))
                + " AND col_id=" + std::to_string(f.table().colIdAt(3))).c_str()).value_or(0) == 1.0);
    }

    SECTION("RowsChanged upserts rows and their cells; RowsRemoved cascades")
    {
        PersistFixture f("persist-rows");
        const auto inserted = f.model.insertRows(f.tableId, 2, 1);
        REQUIRE(inserted.size() == 1);
        const EntityId newRow = inserted.front();
        f.model.cellAt(f.tableId, newRow, f.table().colIdAt(0)).value = core::CellValue::text("new row");
        f.model.setRowHeight(f.tableId, 2, 55.5);
        f.model.setRowFilteredOut(f.tableId, 2, true);
        f.persist();

        const std::string rowWhere = " WHERE id = " + std::to_string(newRow);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM table_rows" + rowWhere).c_str()).value_or(0) == 1);
        CHECK(queryReal(f.db(), ("SELECT height FROM table_rows" + rowWhere).c_str()).value_or(0) == 55.5);
        CHECK(queryInt(f.db(), ("SELECT filtered_out FROM table_rows" + rowWhere).c_str()).value_or(0) == 1);
        CHECK(queryText(f.db(),
            ("SELECT raw_text FROM cells WHERE row_id = " + std::to_string(newRow)).c_str()).value_or("")
            == "new row");

        // Removal deletes the row and cascades its cells.
        const EntityId removedRow = f.table().rowIdAt(4);
        f.model.cellAt(f.tableId, removedRow, f.table().colIdAt(1)).value = core::CellValue::number(1);
        f.persist();
        CHECK(rowCount(f.db(),
            ("SELECT count(*) FROM cells WHERE row_id = " + std::to_string(removedRow)).c_str()) == 1);
        f.model.removeRows(f.tableId, 4, 1);
        f.persist();
        CHECK(queryInt(f.db(),
            ("SELECT count(*) FROM table_rows WHERE id = " + std::to_string(removedRow)).c_str()).value_or(1)
            == 0);
        CHECK(rowCount(f.db(),
            ("SELECT count(*) FROM cells WHERE row_id = " + std::to_string(removedRow)).c_str()) == 0);
    }

    SECTION("ColsChanged and ColsRemoved")
    {
        PersistFixture f("persist-cols");
        const auto inserted = f.model.insertColumns(f.tableId, 1, 1);
        REQUIRE(inserted.size() == 1);
        const EntityId newCol = inserted.front();
        f.model.setColumnWidth(f.tableId, 1, 71.5);
        f.persist();
        CHECK(queryReal(f.db(),
            ("SELECT width FROM table_cols WHERE id = " + std::to_string(newCol)).c_str()).value_or(0) == 71.5);

        const EntityId removedCol = f.table().colIdAt(3);
        f.model.cellAt(f.tableId, f.table().rowIdAt(1), removedCol).value = core::CellValue::number(9);
        f.persist();
        f.model.removeColumns(f.tableId, 3, 1);
        f.persist();
        CHECK(queryInt(f.db(),
            ("SELECT count(*) FROM table_cols WHERE id = " + std::to_string(removedCol)).c_str()).value_or(1)
            == 0);
        CHECK(rowCount(f.db(),
            ("SELECT count(*) FROM cells WHERE col_id = " + std::to_string(removedCol)).c_str()) == 0);
    }

    SECTION("TableOptionsChanged upserts the tables row and rewrites rules")
    {
        PersistFixture f("persist-options");
        // The rule style must exist before conditional_rules references it.
        core::CellStyle warn;
        warn.bgColor = "#FFDDDD";
        const std::int32_t warnStyle = f.model.internStyle(warn);
        f.persist();
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM cell_styles WHERE id = "
            + std::to_string(warnStyle)).c_str()).value_or(0) == 1);

        core::Table::Options options = f.table().options;
        options.footerRows = 1;
        options.freezeHeaderRows = true;
        options.showTitle = false;
        options.alternatingRows = false;
        options.defaultRowHeight = 30.0;
        options.theme.headerFill = "#333333";
        f.model.setTableOptions(f.tableId, options);
        f.model.setSortRules(f.tableId, R"([{"col":1,"ascending":true}])");
        f.model.setFilterRules(f.tableId, R"([{"col":1,"op":"lt","value":5}])");

        core::Json rules = core::Json::array();
        core::Json rule = core::Json::object();
        rule["id"] = static_cast<std::int64_t>(77);
        f.model.reserveId(77);
        rule["scope"] = core::Json::object();
        rule["priority"] = static_cast<std::int64_t>(1);
        rule["kind"] = "between";
        rule["expr"] = "1;9";
        rule["styleId"] = static_cast<std::int64_t>(warnStyle);
        rule["enabled"] = false;
        rules.push_back(rule);
        f.model.setConditionalRules(f.tableId, rules.dump());
        f.persist();

        const std::string tablesWhere = " WHERE object_id = " + std::to_string(f.tableId);
        CHECK(queryInt(f.db(), ("SELECT footer_rows FROM tables" + tablesWhere).c_str()).value_or(0) == 1);
        CHECK(queryInt(f.db(), ("SELECT freeze_header_rows FROM tables" + tablesWhere).c_str()).value_or(0)
            == 1);
        CHECK(queryInt(f.db(), ("SELECT show_title FROM tables" + tablesWhere).c_str()).value_or(1) == 0);
        CHECK(queryReal(f.db(), ("SELECT default_row_height FROM tables" + tablesWhere).c_str()).value_or(0)
            == 30.0);
        CHECK(queryText(f.db(), ("SELECT sort_rules_json FROM tables" + tablesWhere).c_str()).value_or("")
            != "");
        CHECK(rowCount(f.db(), ("SELECT count(*) FROM conditional_rules WHERE table_id = "
            + std::to_string(f.tableId)).c_str()) == 1);
        CHECK(queryText(f.db(), ("SELECT rule_kind FROM conditional_rules WHERE table_id = "
            + std::to_string(f.tableId)).c_str()).value_or("") == "between");
        CHECK(queryInt(f.db(), ("SELECT enabled FROM conditional_rules WHERE table_id = "
            + std::to_string(f.tableId)).c_str()).value_or(1) == 0);
        CHECK(queryText(f.db(), ("SELECT scope_json FROM conditional_rules WHERE table_id = "
            + std::to_string(f.tableId)).c_str()).value_or("") == "{}");

        // A second rewrite replaces the rows instead of appending.
        f.model.setConditionalRules(f.tableId, core::Json::array().dump());
        f.persist();
        CHECK(rowCount(f.db(), ("SELECT count(*) FROM conditional_rules WHERE table_id = "
            + std::to_string(f.tableId)).c_str()) == 0);
    }

    SECTION("MergedRangesChanged rewrites the merged_ranges rows")
    {
        PersistFixture f("persist-merged");
        REQUIRE(f.model.mergeCells(f.tableId, 2, 1, 2, 2));
        f.persist();
        CHECK(rowCount(f.db(), ("SELECT count(*) FROM merged_ranges WHERE table_id = "
            + std::to_string(f.tableId)).c_str()) == 1);
        const EntityId startRow = f.table().rowIdAt(2);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM merged_ranges WHERE start_row_id = "
            + std::to_string(startRow)).c_str()).value_or(0) == 1);

        f.model.unmergeCells(f.tableId, 2, 1);
        f.persist();
        CHECK(rowCount(f.db(), ("SELECT count(*) FROM merged_ranges WHERE table_id = "
            + std::to_string(f.tableId)).c_str()) == 0);
    }

    SECTION("ObjectAdded writes canvas objects with their specialisation")
    {
        PersistFixture f("persist-object-added");
        auto& second = f.model.addTable(f.sheetId, "Second", 300.0, 300.0, 3, 2);
        f.model.cellAt(second.id(), second.rowIdAt(1), second.colIdAt(1)).value =
            core::CellValue::number(7);
        f.persist();

        const std::string objWhere = " WHERE id = " + std::to_string(second.id());
        CHECK(queryText(f.db(), ("SELECT obj_type FROM canvas_objects" + objWhere).c_str()).value_or("")
            == "table");
        CHECK(queryText(f.db(), ("SELECT name FROM canvas_objects" + objWhere).c_str()).value_or("")
            == "Second");
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM tables WHERE object_id = "
            + std::to_string(second.id())).c_str()).value_or(0) == 1);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM table_rows WHERE table_id = "
            + std::to_string(second.id())).c_str()).value_or(0) == 3);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM table_cols WHERE table_id = "
            + std::to_string(second.id())).c_str()).value_or(0) == 2);
        CHECK(queryReal(f.db(), ("SELECT num_value FROM cells WHERE table_id = "
            + std::to_string(second.id())).c_str()).value_or(0) == 7.0);

        // A chart object gains its charts row.
        auto chartObject = std::make_unique<core::Chart>(kInvalidId, f.sheetId, "图表");
        chartObject->chartType = core::Chart::kPie;
        chartObject->title = "占比";
        EntityId chartId = f.model.addObject(std::move(chartObject)).id();
        f.persist();
        CHECK(queryText(f.db(), ("SELECT chart_type FROM charts WHERE object_id = "
            + std::to_string(chartId)).c_str()).value_or("") == "pie");
        CHECK(queryText(f.db(), ("SELECT obj_type FROM canvas_objects WHERE id = "
            + std::to_string(chartId)).c_str()).value_or("") == "chart");

        // ObjectChanged moves geometry.
        f.model.setObjectBounds(chartId, Rect{10.0, 20.0, 50.0, 60.0});
        f.persist();
        CHECK(queryReal(f.db(), ("SELECT x FROM canvas_objects WHERE id = "
            + std::to_string(chartId)).c_str()).value_or(0) == 10.0);
        CHECK(queryReal(f.db(), ("SELECT height FROM canvas_objects WHERE id = "
            + std::to_string(chartId)).c_str()).value_or(0) == 60.0);

        // A query table object writes query_tables including the cached result.
        auto qt = std::make_unique<core::QueryTable>(kInvalidId, f.sheetId, "查询表");
        qt->sqlText = "SELECT 1";
        core::QueryResult result;
        result.columns = {"one"};
        result.rows.push_back({core::CellValue::number(1)});
        qt->setResult(std::move(result));
        EntityId qtId = f.model.addObject(std::move(qt)).id();
        f.persist();
        CHECK(queryText(f.db(), ("SELECT sql_text FROM query_tables WHERE object_id = "
            + std::to_string(qtId)).c_str()).value_or("") == "SELECT 1");
        CHECK(queryText(f.db(), ("SELECT cached_result_json FROM query_tables WHERE object_id = "
            + std::to_string(qtId)).c_str()).value_or("").find("one") != std::string::npos);
    }

    SECTION("ObjectRemoved cascades through rows, columns and cells")
    {
        PersistFixture f("persist-object-removed");
        auto& second = f.model.addTable(f.sheetId, "Second", 300.0, 300.0, 3, 2);
        const EntityId secondId = second.id();
        f.model.cellAt(secondId, second.rowIdAt(1), second.colIdAt(0)).value =
            core::CellValue::number(7);
        f.model.cellAt(secondId, second.rowIdAt(0), second.colIdAt(0)).value =
            core::CellValue::text("名称"); // the header row: kept in header_cells
        f.persist();
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM cells WHERE table_id = "
            + std::to_string(secondId)).c_str()).value_or(0) == 1);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM header_cells WHERE table_id = "
            + std::to_string(secondId)).c_str()).value_or(0) == 1);

        CHECK(f.model.removeObject(secondId));
        f.persist();
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM canvas_objects WHERE id = "
            + std::to_string(secondId)).c_str()).value_or(1) == 0);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM tables WHERE object_id = "
            + std::to_string(secondId)).c_str()).value_or(1) == 0);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM table_rows WHERE table_id = "
            + std::to_string(secondId)).c_str()).value_or(1) == 0);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM table_cols WHERE table_id = "
            + std::to_string(secondId)).c_str()).value_or(1) == 0);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM cells WHERE table_id = "
            + std::to_string(secondId)).c_str()).value_or(1) == 0);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM header_cells WHERE table_id = "
            + std::to_string(secondId)).c_str()).value_or(1) == 0);
    }

    SECTION("Sheet events upsert, reorder and delete")
    {
        PersistFixture f("persist-sheets");
        EntityId second = f.model.addSheet("第二页").id;
        f.persist();
        CHECK(queryText(f.db(), ("SELECT name FROM sheets WHERE id = " + std::to_string(second)).c_str())
            .value_or("") == "第二页");

        f.model.setSheetAppearance(second, "#202030", true);
        f.persist();
        CHECK(queryText(f.db(), ("SELECT bg_color FROM sheets WHERE id = " + std::to_string(second)).c_str())
            .value_or("") == "#202030");
        CHECK(queryInt(f.db(), ("SELECT show_grid FROM sheets WHERE id = " + std::to_string(second)).c_str())
            .value_or(0) == 1);

        f.model.setSheetView(second, 2.5, 12.0, 34.0);
        f.persist();
        CHECK(queryReal(f.db(), ("SELECT zoom FROM sheets WHERE id = " + std::to_string(second)).c_str())
            .value_or(0) == 2.5);

        CHECK(f.model.moveSheet(second, 0));
        f.persist();
        const std::int64_t firstKey = queryInt(f.db(),
            ("SELECT order_key FROM sheets WHERE id = " + std::to_string(second)).c_str()).value_or(0);
        const std::int64_t secondKey = queryInt(f.db(),
            ("SELECT order_key FROM sheets WHERE id = " + std::to_string(f.sheetId)).c_str()).value_or(0);
        CHECK(firstKey < secondKey);

        // Sheet removal cascades its objects. The object id is captured up
        // front: removeSheet destroys the objects it owns.
        const EntityId extraId = f.model.addTable(second, "要消失的表", 0.0, 0.0, 2, 2).id();
        f.persist();
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM canvas_objects WHERE id = "
            + std::to_string(extraId)).c_str()).value_or(0) == 1);
        CHECK(f.model.removeSheet(second));
        f.persist();
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM sheets WHERE id = " + std::to_string(second)).c_str())
            .value_or(1) == 0);
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM canvas_objects WHERE id = "
            + std::to_string(extraId)).c_str()).value_or(1) == 0);
    }

    SECTION("StylesChanged and FormatsChanged upsert pool rows with hashes")
    {
        PersistFixture f("persist-pools");
        core::CellStyle style;
        style.bold = true;
        style.underline = true;
        const std::int32_t styleId = f.model.internStyle(style);
        core::FormatOptions options;
        options.decimals = 3;
        options.currencyCode = "USD";
        const std::int32_t formatId = f.model.internFormat(
            core::CellFormat::of(core::FormatKind::Currency, options));
        f.persist();

        const std::string expectedStyleJson = core::cellStyleToJson(style).dump();
        CHECK(queryText(f.db(), ("SELECT style_json FROM cell_styles WHERE id = "
            + std::to_string(styleId)).c_str()).value_or("") == expectedStyleJson);
        CHECK(queryText(f.db(), ("SELECT hash FROM cell_styles WHERE id = "
            + std::to_string(styleId)).c_str()).value_or("") == core::Sha256::hex(expectedStyleJson));
        CHECK(queryText(f.db(), ("SELECT format_kind FROM cell_formats WHERE id = "
            + std::to_string(formatId)).c_str()).value_or("") == "currency");
        CHECK(queryText(f.db(), ("SELECT options_json FROM cell_formats WHERE id = "
            + std::to_string(formatId)).c_str()).value_or("") ==
            core::formatOptionsToJson(options).dump());
        CHECK(queryText(f.db(), ("SELECT hash FROM cell_formats WHERE id = "
            + std::to_string(formatId)).c_str()).value_or("")
            == core::Sha256::hex(core::cellFormatToJson(
                core::CellFormat::of(core::FormatKind::Currency, options)).dump()));
    }

    SECTION("CustomFunctionsChanged and SqlQueriesChanged rewrite their tables")
    {
        PersistFixture f("persist-scripts");
        core::CustomFunction first;
        first.id = 901;
        first.name = "tax";
        first.code = "export function tax(x){return x;}";
        first.updatedAt = 5;
        core::CustomFunction second;
        second.id = 902;
        second.name = "nip";
        second.code = "export function nip(x){return -x;}";
        second.enabled = false;
        second.updatedAt = 6;
        f.model.reserveId(901);
        f.model.reserveId(902);
        f.model.setCustomFunctions({first, second});
        core::SavedSqlQuery query;
        query.id = 601;
        query.name = "all";
        query.sqlText = "SELECT * FROM t";
        query.autoRefresh = false;
        query.updatedAt = 7;
        f.model.reserveId(601);
        f.model.setSqlQueries({query});
        f.persist();
        CHECK(rowCount(f.db(), "SELECT count(*) FROM custom_functions") == 2);
        CHECK(queryText(f.db(), "SELECT code FROM custom_functions WHERE id = 901").value_or("")
            == "export function tax(x){return x;}");
        CHECK(queryInt(f.db(), "SELECT enabled FROM custom_functions WHERE id = 902").value_or(1) == 0);
        CHECK(queryInt(f.db(), "SELECT auto_refresh FROM sql_queries WHERE id = 601").value_or(1) == 0);

        // The model keeps only one function: the other row must disappear.
        f.model.setCustomFunctions({first});
        f.persist();
        CHECK(rowCount(f.db(), "SELECT count(*) FROM custom_functions") == 1);
        CHECK(queryInt(f.db(), "SELECT count(*) FROM custom_functions WHERE id = 902").value_or(1) == 0);
    }

    SECTION("MetaChanged upserts document_meta and updated_at is bumped")
    {
        PersistFixture f("persist-meta");
        f.model.setMeta("title", "新标题");
        f.model.setMeta("locale", "en_US");
        const std::string updatedBefore = queryText(f.db(),
            "SELECT value FROM document_meta WHERE key = 'updated_at'").value_or("");
        f.persist();
        CHECK(queryText(f.db(), "SELECT value FROM document_meta WHERE key = 'title'").value_or("")
            == "新标题");
        CHECK(queryText(f.db(), "SELECT value FROM document_meta WHERE key = 'locale'").value_or("")
            == "en_US");
        const std::string updatedAfter = queryText(f.db(),
            "SELECT value FROM document_meta WHERE key = 'updated_at'").value_or("");
        CHECK_FALSE(updatedAfter.empty());
        CHECK(updatedAfter != updatedBefore);
    }

    SECTION("DocumentReloaded rewrites everything and resets ids")
    {
        PersistFixture f("persist-reload");
        f.model.resetToNew();
        REQUIRE(f.events.events.size() == 1);
        CHECK(f.events.events.front().kind == core::DocumentChangeEvent::Kind::DocumentReloaded);
        f.persist();
        // The old table is gone, the starter document is on disk.
        CHECK(queryInt(f.db(), ("SELECT count(*) FROM canvas_objects WHERE id = "
            + std::to_string(f.tableId)).c_str()).value_or(1) == 0);
        CHECK(rowCount(f.db(), "SELECT count(*) FROM canvas_objects") == 1);
        CHECK(queryInt(f.db(), "SELECT count(*) FROM table_rows") == 6);
    }
}

// ---- external interoperability ----------------------------------------------------------------

TEST_CASE("v_cells_readable serves external SQL tools", "[storage][repository][view]")
{
    TempDir dir("readable-view");
    RichDoc doc;
    buildRichDocument(doc);
    SqliteDocumentRepository repo;
    REQUIRE_OK(repo.create(dir.file("doc.ousia"), doc.model));
    SqliteConnection& db = repo.connection();

    // The view is queried through the same C API an external tool would use.
    std::string error;
    Statement stmt = db.prepare(
        "SELECT sheet_name, table_name, row_order, col_order, col_title, value_type, display_value,"
        " col_formula_source FROM v_cells_readable ORDER BY sheet_name, table_name, row_order, col_order",
        &error);
    REQUIRE(stmt.isValid());

    struct Row {
        std::string sheet;
        std::string table;
        std::int64_t rowOrder;
        std::int64_t colOrder;
        std::string title;
        std::int64_t valueType;
        std::string display;
        std::string formula;
    };
    std::vector<Row> rows;
    while (stmt.step(&error)) {
        rows.push_back(Row{stmt.text(0), stmt.text(1), stmt.int64(2), stmt.int64(3), stmt.text(4), stmt.int64(5),
            stmt.text(6), stmt.text(7)});
    }
    REQUIRE(error.empty());
    REQUIRE(rows.size() >= 20);

    // First data cell: the first body row of 预算 (sheet 概览), under the
    // title of its column. The header cells themselves are not data: they are
    // in header_cells, and only their text shows here.
    CHECK(rows.front().sheet == "概览");
    CHECK(rows.front().table == "预算");
    CHECK(rows.front().valueType == 2);
    CHECK(rows.front().display == "分类");
    CHECK(rows.front().title == "项目");
    CHECK(rows.front().formula.empty());
    CHECK(rowCount(db, ("SELECT count(*) FROM header_cells WHERE table_id = " + std::to_string(doc.tableA)).c_str()) == 6);
    CHECK(queryText(db, ("SELECT raw_text FROM header_cells WHERE table_id = " + std::to_string(doc.tableA)
        + " AND col_id = " + std::to_string(doc.formulaCol)).c_str()).value_or("") == "税额");

    // The data rows of a formula column are marked as computed (value_type 6)
    // and expose the column's formula; what they display is the result. Every
    // other cell belongs to a data column: no formula is named.
    bool sawFormula = false;
    bool sawFailing = false;
    for (const Row& row : rows) {
        if (row.table != "预算") {
            continue;
        }
        INFO("row " << row.rowOrder << " col " << row.colOrder << " type " << row.valueType << " display ["
                    << row.display << "] formula [" << row.formula << "]");
        if (row.valueType == 6) {
            sawFormula = true;
            CHECK_FALSE(row.formula.empty());
            if (row.formula == "小计 * 0.1") {
                CHECK((row.display == "1.5" || row.display == "3.0" || row.display == "4.5" || row.display == "6.0"
                    || row.display == "7.5"));
            } else {
                sawFailing = true;
                CHECK(row.formula == "1 / 0");
                CHECK(row.display.empty()); // an error has no display text of its own
            }
        } else if (row.colOrder >= 262144) { // the fifth and sixth columns: the formula columns
            // The footer cell of a formula column names its formula too; it
            // is not computed, so it is not marked.
            CHECK(row.display == "合计");
            CHECK((row.title == "税额" || row.title == "校验"));
            CHECK_FALSE(row.formula.empty());
        } else {
            CHECK(row.formula.empty());
        }
    }
    CHECK(sawFormula);
    CHECK(sawFailing);

    // Row/col order keys come through so external consumers can sort.
    std::int64_t previousRowOrder = -1000000000;
    for (const Row& row : rows) {
        CHECK(row.rowOrder >= previousRowOrder);
        previousRowOrder = row.rowOrder;
    }
    REQUIRE_OK(repo.close());
}

// ---- crash recovery ---------------------------------------------------------------------------

TEST_CASE("WAL recovers committed work after a crash and drops uncommitted work",
    "[storage][repository][wal]")
{
    TempDir dir("wal-crash");
    const auto file = dir.file("doc.ousia");
    core::DocumentModel model;
    core::DocumentChangeEventCollector events;
    model.setEventSink(&events);
    model.resetToNew();
    const EntityId sheetId = model.sheets().front().id;
    model.addTable(sheetId, "Crash", 0.0, 0.0, 3, 2);
    SqliteDocumentRepository repo;
    REQUIRE_OK(repo.create(file, model));
    REQUIRE_OK(repo.close());

    // Child A: commit a row through its own connection and die without
    // closing, so the committed frames stay in the WAL.
    {
        const pid_t pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            SqliteConnection child;
            if (!child.open(file, SqliteConnection::OpenMode::ReadWrite)) {
                _exit(1);
            }
            child.exec("BEGIN IMMEDIATE");
            if (!child.exec(
                "INSERT INTO table_rows(id, table_id, order_key, height)"
                " SELECT 987654321, object_id, 987654, 26.0 FROM tables LIMIT 1").ok) {
                _exit(2);
            }
            if (!child.commit().ok) {
                _exit(3);
            }
            _exit(0); // crash: no checkpoint, no close
        }
        int wstatus = 0;
        REQUIRE(::waitpid(pid, &wstatus, 0) == pid);
        REQUIRE(WIFEXITED(wstatus));
        REQUIRE(WEXITSTATUS(wstatus) == 0);
    }

    {
        core::DocumentModel loaded;
        SqliteDocumentRepository repo2;
        REQUIRE_OK(repo2.open(file, loaded));
        CHECK(queryInt(repo2.connection(), "SELECT count(*) FROM table_rows WHERE id = 987654321")
            .value_or(0) == 1);
        REQUIRE_OK(repo2.close());
    }

    // Child B: write inside a transaction that never commits, then crash.
    {
        const pid_t pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            SqliteConnection child;
            if (!child.open(file, SqliteConnection::OpenMode::ReadWrite)) {
                _exit(1);
            }
            if (!child.beginImmediate().ok) {
                _exit(2);
            }
            if (!child.exec(
                "INSERT INTO table_rows(id, table_id, order_key, height)"
                " SELECT 987654322, object_id, 987655, 26.0 FROM tables LIMIT 1").ok) {
                _exit(3);
            }
            _exit(0); // crash with an open transaction
        }
        int wstatus = 0;
        REQUIRE(::waitpid(pid, &wstatus, 0) == pid);
        REQUIRE(WIFEXITED(wstatus));
        REQUIRE(WEXITSTATUS(wstatus) == 0);
    }

    {
        core::DocumentModel loaded;
        SqliteDocumentRepository repo3;
        REQUIRE_OK(repo3.open(file, loaded));
        // Committed data survived; the uncommitted row never appeared.
        CHECK(queryInt(repo3.connection(), "SELECT count(*) FROM table_rows WHERE id = 987654321")
            .value_or(0) == 1);
        CHECK(queryInt(repo3.connection(), "SELECT count(*) FROM table_rows WHERE id = 987654322")
            .value_or(0) == 0);
        REQUIRE_OK(repo3.close());
    }
}

// ---- maintenance ------------------------------------------------------------------------------

TEST_CASE("vacuumInto produces a complete standalone file", "[storage][repository][vacuum]")
{
    TempDir dir("vacuum");
    const auto file = dir.file("doc.ousia");
    core::DocumentModel model;
    core::DocumentChangeEventCollector events;
    model.setEventSink(&events);
    model.resetToNew();
    const EntityId sheetId = model.sheets().front().id;
    auto& table = model.addTable(sheetId, "Keep", 0.0, 0.0, 4, 3);
    model.cellAt(table.id(), table.rowIdAt(1), table.colIdAt(1)).value = core::CellValue::number(42);
    SqliteDocumentRepository repo;
    REQUIRE_OK(repo.create(file, model));

    const auto target = dir.file("copy.ousia");
    REQUIRE_OK(repo.vacuumInto(target));
    CHECK(std::filesystem::exists(target));
    CHECK_FALSE(std::filesystem::exists(dir.file("copy.ousia-wal")));
    CHECK_FALSE(std::filesystem::exists(dir.file("copy.ousia-shm")));
    // The target must not already exist.
    CHECK_FALSE(repo.vacuumInto(target).ok);

    // The copy opens on its own with the full content.
    core::DocumentModel loaded;
    SqliteDocumentRepository repo2;
    REQUIRE_OK(repo2.open(target, loaded));
    CHECK(loaded.tableById(table.id()) != nullptr);
    CHECK(loaded.tableById(table.id())->cell(table.rowIdAt(1), table.colIdAt(1))->value
        == core::CellValue::number(42));
    REQUIRE_OK(repo2.close());
    REQUIRE_OK(repo.close());
}

TEST_CASE("collectPoolGarbage removes unreferenced pool rows", "[storage][repository][garbage]")
{
    PersistFixture f("pool-garbage");
    core::CellStyle used;
    used.bold = true;
    const std::int32_t usedStyle = f.model.internStyle(used);
    core::CellStyle orphan;
    orphan.italic = true;
    const std::int32_t orphanStyle = f.model.internStyle(orphan);
    core::FormatOptions options;
    options.decimals = 1;
    const std::int32_t usedFormat = f.model.internFormat(
        core::CellFormat::of(core::FormatKind::Number, options));
    const std::int32_t orphanFormat = f.model.internFormat(
        core::CellFormat::of(core::FormatKind::Text, core::FormatOptions{}));

    const EntityId rowA = f.table().rowIdAt(1);
    const EntityId rowB = f.table().rowIdAt(2);
    const EntityId col = f.table().colIdAt(0);
    f.model.cellAt(f.tableId, rowA, col).styleId = usedStyle;
    f.model.cellAt(f.tableId, rowA, col).formatId = usedFormat;
    f.model.cellAt(f.tableId, rowB, col).styleId = orphanStyle;
    f.model.cellAt(f.tableId, rowB, col).formatId = orphanFormat;
    f.persist();
    CHECK(rowCount(f.db(), "SELECT count(*) FROM cell_styles") == 2);
    CHECK(rowCount(f.db(), "SELECT count(*) FROM cell_formats") == 2);

    // Dropping the cell that referenced style/format orphans them on disk.
    f.model.eraseCell(f.tableId, rowB, col);
    f.persist();
    CHECK(rowCount(f.db(), ("SELECT count(*) FROM cell_styles WHERE id = "
        + std::to_string(orphanStyle)).c_str()) == 1);

    std::size_t removedStyles = 0;
    std::size_t removedFormats = 0;
    REQUIRE_OK(f.repo.collectPoolGarbage(f.model, removedStyles, removedFormats));
    CHECK(removedStyles == 1);
    CHECK(removedFormats == 1);
    CHECK(queryInt(f.db(), ("SELECT count(*) FROM cell_styles WHERE id = "
        + std::to_string(usedStyle)).c_str()).value_or(0) == 1);
    CHECK(queryInt(f.db(), ("SELECT count(*) FROM cell_styles WHERE id = "
        + std::to_string(orphanStyle)).c_str()).value_or(0) == 0);
    CHECK(queryInt(f.db(), ("SELECT count(*) FROM cell_formats WHERE id = "
        + std::to_string(usedFormat)).c_str()).value_or(0) == 1);

    // A second pass finds nothing left to remove.
    REQUIRE_OK(f.repo.collectPoolGarbage(f.model, removedStyles, removedFormats));
    CHECK(removedStyles == 0);
    CHECK(removedFormats == 0);
}

// ---- performance report ------------------------------------------------------------------------

namespace {

struct Stopwatch {
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    double ms() const
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
            .count();
    }
};

void measureCellDocument(const char* label, int rows, int cols, const std::filesystem::path& file)
{
    core::DocumentModel model;
    core::DocumentChangeEventCollector events;
    model.setEventSink(&events);
    model.resetToNew();
    events.clear();
    const EntityId sheetId = model.sheets().front().id;
    auto& table = model.addTable(sheetId, "Big", 0.0, 0.0, rows, cols);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            table.cellOrCreate(table.rowIdAt(r), table.colIdAt(c)).value =
                core::CellValue::number(static_cast<double>(r * cols + c));
        }
    }

    SqliteDocumentRepository repo;
    Stopwatch createTimer;
    REQUIRE_OK(repo.create(file, model));
    const double createMs = createTimer.ms();
    REQUIRE_OK(repo.close());

    core::DocumentModel loaded;
    loaded.setEventSink(&events);
    SqliteDocumentRepository repo2;
    Stopwatch openTimer;
    REQUIRE_OK(repo2.open(file, loaded));
    const double openMs = openTimer.ms();
    events.clear(); // drop the DocumentReloaded event: measure one cell edit

    // A single-cell edit: one event, one transaction.
    const auto* loadedTable = loaded.tableById(table.id());
    REQUIRE(loadedTable != nullptr);
    loaded.cellAt(table.id(), loadedTable->rowIdAt(1), loadedTable->colIdAt(1)).value =
        core::CellValue::number(-1.0);
    REQUIRE(events.events.size() == 1);
    Stopwatch persistTimer;
    REQUIRE_OK(repo2.persist(loaded, events.events));
    const double persistMs = persistTimer.ms();
    events.clear();

    // The first row is the header row: its cells are in header_cells.
    CHECK(queryInt(repo2.connection(), "SELECT count(*) FROM cells").value_or(0) == (rows - 1) * cols);
    CHECK(queryInt(repo2.connection(), "SELECT count(*) FROM header_cells").value_or(0) == cols);
    REQUIRE_OK(repo2.close());

    std::printf("[benchmark] %s (%d cells): create %.1f ms, open %.1f ms, single-cell persist %.3f ms\n",
        label, rows * cols, createMs, openMs, persistMs);
    std::fflush(stdout);
    WARN("[benchmark] " << label << " (" << rows * cols << " cells): create " << createMs << " ms, open "
        << openMs << " ms, single-cell persist " << persistMs << " ms");
}

} // namespace

TEST_CASE("benchmark: open a 10,000 and 100,000 cell document", "[storage][repository][benchmark]")
{
    TempDir dir("benchmark");
    measureCellDocument("10k cells", 100, 100, dir.file("ten-k.ousia"));
    measureCellDocument("100k cells", 1000, 100, dir.file("hundred-k.ousia"));
}

TEST_CASE("A column formula round-trips without the formula engine", "[storage][repository]")
{
    TempDir dir("plain-formula");
    const auto file = dir.file("plain.ousia");
    SqliteDocumentRepository repo;

    // A document assembled without the formula engine (import, tests) holds
    // the column's formula and the results as they were computed.
    EntityId tableId = 0;
    const std::string ir = R"({"version":2,"mode":"expr","template":"__C(0) * 2","refs":[]})";
    {
        core::DocumentModel model;
        model.resetToNew();
        core::Table& table = model.addTable(model.sheets().front().id, "数据", 0.0, 0.0, 3, 2);
        tableId = table.id();
        table.cellOrCreate(table.rowIdAt(0), table.colIdAt(0)).value = core::CellValue::text("数量");
        table.cellOrCreate(table.rowIdAt(0), table.colIdAt(1)).value = core::CellValue::text("两倍");
        table.cellOrCreate(table.rowIdAt(1), table.colIdAt(0)).value = core::CellValue::number(21);
        table.cellOrCreate(table.rowIdAt(1), table.colIdAt(1)).value = core::CellValue::number(42);
        table.cellOrCreate(table.rowIdAt(2), table.colIdAt(1)).value = core::CellValue::text("not computed");
        model.setColumnFormula(tableId, table.colIdAt(1), "数量 * 2", ir);
        REQUIRE_OK(repo.create(file, model));
        repo.close();
    }

    core::DocumentModel loaded;
    REQUIRE_OK(repo.open(file, loaded));
    const core::Table* table = loaded.tableById(tableId);
    REQUIRE(table != nullptr);
    const core::Table::Column& column = table->cols[1];
    CHECK(column.isFormula());
    CHECK(column.formulaSource == "数量 * 2");
    CHECK(column.formulaIr == ir);
    CHECK(table->isFormulaColumn(1));
    // The data rows come back as they were stored, marked as computed.
    CHECK(table->valueAt(1, 1).number() == 42);
    CHECK(table->valueAt(2, 1).text() == "not computed");
    // The header row of the column is not computed: it stays the title.
    CHECK(table->valueAt(0, 1).text() == "两倍");
    // A cell of a data column is never marked.
    CHECK_FALSE(table->isFormulaColumn(0));
    CHECK(queryInt(repo.connection(), "SELECT count(*) FROM table_cols WHERE formula_source IS NOT NULL").value_or(-1) == 1);
    CHECK(queryInt(repo.connection(), "SELECT count(*) FROM cells WHERE value_type = 6").value_or(-1) == 2);
    REQUIRE_OK(repo.close());
}
