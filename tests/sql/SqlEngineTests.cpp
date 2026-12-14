#include <catch2/catch_all.hpp>

#include "sql/SqlFixture.h"

#include <algorithm>
#include <string>
#include <vector>

namespace core = ousia::core;
using ousia::core::EntityId;
using ousia::sql::SqlErrorKind;
using ousia::sql::SqlQueryEngine;
using ousia::sql::SqlRun;
using ousia::sql::TableInfo;

namespace {

const TableInfo* findTable(const std::vector<TableInfo>& tables, std::string_view name,
    std::string_view qualifiedName)
{
    for (const TableInfo& table : tables) {
        if (table.name == name && table.qualifiedName == qualifiedName) {
            return &table;
        }
    }
    return nullptr;
}

std::vector<std::string> textColumn(const SqlRun& run, int col)
{
    std::vector<std::string> values;
    for (int row = 0; row < static_cast<int>(run.output.rows.size()); ++row) {
        values.push_back(ousia::sqltest::textAt(run, row, col));
    }
    return values;
}

std::vector<double> numberColumn(const SqlRun& run, int col)
{
    std::vector<double> values;
    for (int row = 0; row < static_cast<int>(run.output.rows.size()); ++row) {
        values.push_back(ousia::sqltest::numberAt(run, row, col));
    }
    return values;
}

// Text of every column of one result row (typeof() results and so on).
std::vector<std::string> textRow(const SqlRun& run, int row)
{
    const std::vector<core::CellValue>& cells = run.output.rows.at(static_cast<std::size_t>(row));
    std::vector<std::string> values;
    values.reserve(cells.size());
    for (const core::CellValue& value : cells) {
        values.push_back(value.text());
    }
    return values;
}

} // namespace

TEST_CASE("refreshSchema registers every participating grid", "[sql][schema]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    // Sorted by name; one entry per participating grid.
    const std::vector<TableInfo>& tables = engine.tables();
    REQUIRE(tables.size() == 6);
    REQUIRE(std::is_sorted(tables.begin(), tables.end(), [](const TableInfo& a, const TableInfo& b) {
        return std::tie(a.name, a.qualifiedName) < std::tie(b.name, b.qualifiedName);
    }));

    const TableInfo* sales = findTable(tables, "销售明细", "2026明细::销售明细");
    REQUIRE(sales != nullptr);
    CHECK(sales->sheetName == "2026明细");
    CHECK(sales->gridId == fixture.salesId);
    CHECK_FALSE(sales->isQueryTable);
    CHECK(sales->columns == std::vector<std::string>{"产品分类", "单价", "数量", "已结算"});
    CHECK(sales->columnTypes == std::vector<std::string>{"TEXT", "INTEGER", "INTEGER", "INTEGER"});
    CHECK(sales->rowCount == 4);

    const TableInfo* queryTable = findTable(tables, "汇总结果", "2026明细::汇总结果");
    REQUIRE(queryTable != nullptr);
    CHECK(queryTable->isQueryTable);
    CHECK(queryTable->gridId == fixture.queryId);
    CHECK(queryTable->columns == std::vector<std::string>{"分类", "总额"});
    CHECK(queryTable->columnTypes == std::vector<std::string>{"TEXT", "INTEGER"});
    CHECK(queryTable->rowCount == 2);

    // Inferred types of the value-type table, including BLANK for all-empty.
    const TableInfo* types = findTable(tables, "类型表", "配置::类型表");
    REQUIRE(types != nullptr);
    CHECK(types->columns
        == std::vector<std::string>{"空值", "整数", "小数", "大整数", "超大整数", "布尔", "日期", "日期时间", "时长",
            "文本", "属性", "混合"});
    CHECK(types->columnTypes
        == std::vector<std::string>{"BLANK", "INTEGER", "REAL", "INTEGER", "REAL", "INTEGER", "TEXT", "TEXT",
            "REAL", "TEXT", "TEXT", "TEXT"});
}

TEST_CASE("Column names use header text, letters and dedup suffixes", "[sql][columns]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    // SELECT * exposes exactly the deduplicated data columns.
    SqlRun run = engine.run("SELECT * FROM \"模板\"");
    REQUIRE(run.ok());
    CHECK(run.output.columns == std::vector<std::string>{"金额", "金额_2", "C", "数量"});
    REQUIRE(run.output.rows.size() == 3);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 10);
    CHECK(ousia::sqltest::numberAt(run, 0, 1) == 20);
    CHECK(ousia::sqltest::textAt(run, 1, 2) == "乙");

    // Only the header row names the columns: text further down does not.
    CHECK(engine.run("SELECT \"合计\" FROM \"模板\"").error.kind == SqlErrorKind::NoSuchTable);
}

TEST_CASE("Hidden columns carry row numbers and positional aliases", "[sql][columns]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    // _row_index is the grid's row number. The header row is 0 and is not a
    // row of the table, as little as the footer row is: the body rows are
    // 1, 2, 3.
    SqlRun run = engine.run("SELECT \"_row_index\" FROM \"模板\" ORDER BY rowid");
    REQUIRE(run.ok());
    CHECK(numberColumn(run, 0) == std::vector<double>{1, 2, 3});

    // _col_<letter> aliases a grid column stably, bypassing header names.
    run = engine.run("SELECT \"_col_A\", \"_col_B\", \"_col_C\" FROM \"模板\" ORDER BY rowid");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 3);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 10);
    CHECK(ousia::sqltest::numberAt(run, 0, 1) == 20);
    CHECK(ousia::sqltest::textAt(run, 1, 2) == "乙");
    CHECK(ousia::sqltest::isNullAt(run, 1, 1)); // the error cell at B3
    CHECK(run.output.warnings.size() == 1);

    // Explicit hidden columns also filter and seek.
    run = engine.run("SELECT \"单价\" FROM \"销售明细\" WHERE \"_row_index\" = 3");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 1);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 200);
}

TEST_CASE("rowid is the row number of the grid", "[sql][rowid]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    // The data rows start at row 1, under the header row.
    SqlRun run = engine.run("SELECT \"单价\" FROM \"销售明细\" WHERE rowid = 2");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 1);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 100);

    // The header row, number 0, does not exist as a row of the virtual table.
    run = engine.run("SELECT \"单价\" FROM \"销售明细\" WHERE rowid = 0");
    REQUIRE(run.ok());
    CHECK(run.output.rows.empty());

    // rowid IN (...) seeks each element; rowid 0 is skipped, rowid 4 is the
    // last data row.
    run = engine.run("SELECT \"单价\" FROM \"销售明细\" WHERE rowid IN (0, 4) ORDER BY rowid");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 1);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 200);
}

TEST_CASE("Body rows only, and $visible drops hidden and filtered rows", "[sql][rows]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    // Footer content (合计 / 99) never appears.
    SqlRun run = engine.run("SELECT \"金额\", \"C\" FROM \"模板\" ORDER BY rowid");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 3);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 10);
    CHECK(ousia::sqltest::numberAt(run, 1, 0) == 40);
    CHECK(ousia::sqltest::numberAt(run, 2, 0) == 30);
    CHECK(textColumn(run, 1) == std::vector<std::string>{"甲", "乙", "丙"});

    // $visible keeps only the rows that are neither hidden nor filtered out.
    run = engine.run("SELECT \"金额\", \"C\" FROM \"模板$visible\"");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 1);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 10);
    CHECK(ousia::sqltest::textAt(run, 0, 1) == "甲");

    CHECK(engine.run("SELECT COUNT(*) FROM \"模板\"").output.rows.at(0).at(0).number() == 3);
    CHECK(engine.run("SELECT COUNT(*) FROM \"模板$visible\"").output.rows.at(0).at(0).number() == 1);

    // Hidden rows stay in the plain table (they are included by default).
    CHECK(engine.run("SELECT COUNT(*) FROM \"销售明细$visible\"").output.rows.at(0).at(0).number() == 4);
}

TEST_CASE("Qualified and short names; ambiguous short names are skipped", "[sql][names]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    // Unique short name is registered alongside the qualified form.
    for (const std::string& name :
        {std::string("销售明细"), std::string("2026明细::销售明细"), std::string("销售明细$visible"),
            std::string("2026明细::销售明细$visible")}) {
        CAPTURE(name);
        SqlRun run = engine.run("SELECT COUNT(*) FROM \"" + name + "\"");
        INFO(run.error.message);
        REQUIRE(run.ok());
        CHECK(run.output.rows.at(0).at(0).number() == 4);
    }

    ousia::sqltest::AmbiguousFixture ambiguous;
    SqlQueryEngine engine2;
    REQUIRE(engine2.refreshSchema(ambiguous.model));

    SqlRun run = engine2.run("SELECT COUNT(*) FROM \"数据\"");
    CHECK(run.error.kind == SqlErrorKind::NoSuchTable);

    run = engine2.run("SELECT COUNT(*) FROM \"甲::数据\"");
    REQUIRE(run.ok());
    CHECK(run.output.rows.at(0).at(0).number() == 1);
    run = engine2.run("SELECT \"值\" FROM \"乙::数据$visible\"");
    REQUIRE(run.ok());
    CHECK(run.output.rows.at(0).at(0).number() == 2);
}

TEST_CASE("Value mapping covers every cell type", "[sql][values]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    SqlRun run = engine.run("SELECT typeof(\"整数\"), typeof(\"小数\"), typeof(\"大整数\"), typeof(\"超大整数\"), "
                            "typeof(\"布尔\"), typeof(\"日期\"), typeof(\"日期时间\"), typeof(\"时长\"), "
                            "typeof(\"文本\"), typeof(\"空值\") FROM \"类型表\" WHERE \"文本\" = '你好'");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 1);
    CHECK(textRow(run, 0)
        == std::vector<std::string>{"integer", "real", "integer", "real", "integer", "text", "text", "real", "text",
            "null"});

    run = engine.run("SELECT \"整数\", \"小数\", \"大整数\", \"超大整数\", \"布尔\", \"日期\", \"日期时间\", "
                     "\"时长\", \"文本\", \"空值\" FROM \"类型表\" WHERE \"文本\" = '你好'");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 1);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 123);
    CHECK(ousia::sqltest::numberAt(run, 0, 1) == 1.5);
    CHECK(ousia::sqltest::numberAt(run, 0, 2) == 9007199254740992.0);
    CHECK(ousia::sqltest::numberAt(run, 0, 3) == 1e19); // beyond int64 -> stays REAL
    CHECK(ousia::sqltest::numberAt(run, 0, 4) == 1);
    CHECK(ousia::sqltest::textAt(run, 0, 5) == "2026-03-01");              // midnight -> date only
    CHECK(ousia::sqltest::textAt(run, 0, 6) == "2026-03-01 09:30:00");     // 09:30 UTC
    CHECK(ousia::sqltest::numberAt(run, 0, 7) == 5400000);                 // duration in ms
    CHECK(ousia::sqltest::textAt(run, 0, 8) == "你好");
    CHECK(ousia::sqltest::isNullAt(run, 0, 9));
    CHECK(run.output.warnings.empty());
}

TEST_CASE("Error cells map to NULL and report one warning per cell", "[sql][values][warnings]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    SqlRun run = engine.run("SELECT \"金额_2\" FROM \"模板\" ORDER BY rowid");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 3);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 20);
    CHECK(ousia::sqltest::isNullAt(run, 1, 0));
    CHECK(ousia::sqltest::isNullAt(run, 2, 0));
    REQUIRE(run.output.warnings.size() == 1);
    CHECK(run.output.warnings.at(0).find("配置::模板::B3") != std::string::npos);
    CHECK(run.output.warnings.at(0).find("#DIV/0!") != std::string::npos);
    CHECK(run.output.warnings.at(0).find("已按 NULL 处理") != std::string::npos);

    // The warning is per statement: scanning the same cell many times keeps
    // one line, and the next statement starts from a clean slate.
    run = engine.run("SELECT COUNT(*), SUM(a.\"金额_2\") FROM \"模板\" a CROSS JOIN \"模板\" b "
                     "WHERE b.\"_row_index\" > 0");
    REQUIRE(run.ok());
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 9);  // 3x3 rows, error column read nine times
    CHECK(ousia::sqltest::numberAt(run, 0, 1) == 60); // 3 x (20 + NULL + NULL)
    REQUIRE(run.output.warnings.size() == 1);
}

TEST_CASE("JSON cells work with json_extract and json_each", "[sql][values][json]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    SqlRun run = engine.run("SELECT json_extract(\"属性\", '$.a'), json_extract(\"属性\", '$.b[1]') "
                            "FROM \"类型表\" WHERE \"文本\" = '你好'");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 1);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 1);
    CHECK(ousia::sqltest::numberAt(run, 0, 1) == 3);

    run = engine.run("SELECT je.value FROM \"类型表\", json_each(\"类型表\".\"属性\", '$.b') AS je ORDER BY je.value");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 2);
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 2);
    CHECK(ousia::sqltest::numberAt(run, 1, 0) == 3);
}

TEST_CASE("Example query 1: cross-table JOIN + GROUP BY + HAVING", "[sql][examples]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    const std::string sql =
        "SELECT\n"
        "    s.\"产品分类\"                          AS 分类,\n"
        "    COUNT(*)                              AS 订单数,\n"
        "    SUM(s.\"单价\" * s.\"数量\")               AS 税前总额,\n"
        "    ROUND(SUM(s.\"单价\" * s.\"数量\") * (1 + t.\"税率\"), 2) AS 含税总额\n"
        "FROM \"销售明细\" AS s\n"
        "CROSS JOIN \"税率配置\" AS t\n"
        "WHERE s.\"已结算\" = 1\n"
        "GROUP BY s.\"产品分类\"\n"
        "HAVING 税前总额 > 5000\n"
        "ORDER BY 含税总额 DESC";
    SqlRun run = engine.run(sql);
    INFO(run.error.message);
    REQUIRE(run.ok());
    CHECK(run.output.columns == std::vector<std::string>{"分类", "订单数", "税前总额", "含税总额"});
    REQUIRE(run.output.rows.size() == 1); // B 总额 2000 is filtered by HAVING
    CHECK(ousia::sqltest::textAt(run, 0, 0) == "A");
    CHECK(ousia::sqltest::numberAt(run, 0, 1) == 2);
    CHECK(ousia::sqltest::numberAt(run, 0, 2) == 11000);
    CHECK(ousia::sqltest::numberAt(run, 0, 3) == Catch::Approx(12430.0).margin(0.001));
    CHECK_FALSE(run.output.truncated);
    CHECK(run.output.elapsedMs >= 0.0);
}

TEST_CASE("Example query 2: window functions over a CTE", "[sql][examples]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    // Doc 06 section 3.2 example 2. One adaptation against the doc text: no
    // SQLite (plain or virtual tables) exposes rowid of a CTE, so the hidden
    // _row_index column rides through the CTE as 行号 and carries the window
    // order instead.
    const std::string sql =
        "WITH monthly AS (\n"
        "    SELECT \"月份\", \"收入\", \"支出\", (\"收入\" - \"支出\") AS 净额, \"_row_index\" AS 行号\n"
        "    FROM \"月度汇总\"\n"
        ")\n"
        "SELECT\n"
        "    \"月份\",\n"
        "    净额,\n"
        "    SUM(净额) OVER (ORDER BY 行号) AS 累计净额,\n"
        "    净额 - LAG(净额) OVER (ORDER BY 行号) AS 环比变化\n"
        "FROM monthly";
    SqlRun run = engine.run(sql);
    INFO(run.error.message);
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 3);
    CHECK(textColumn(run, 0) == std::vector<std::string>{"2026-01", "2026-02", "2026-03"});
    CHECK(ousia::sqltest::numberAt(run, 0, 1) == 700);
    CHECK(ousia::sqltest::numberAt(run, 0, 2) == 700);
    CHECK(ousia::sqltest::isNullAt(run, 0, 3)); // LAG of the first row
    CHECK(ousia::sqltest::numberAt(run, 1, 2) == 2000);
    CHECK(ousia::sqltest::numberAt(run, 1, 3) == 600);
    CHECK(ousia::sqltest::numberAt(run, 2, 2) == 2300);
    CHECK(ousia::sqltest::numberAt(run, 2, 3) == -1000);
}

TEST_CASE("WITH RECURSIVE works and touches no grid", "[sql][examples]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    SqlRun run = engine.run("WITH RECURSIVE cnt(n) AS (VALUES (1) UNION ALL SELECT n + 1 FROM cnt WHERE n < 5) "
                            "SELECT SUM(n) FROM cnt");
    INFO(run.error.message);
    REQUIRE(run.ok());
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 15);
    CHECK(run.output.sourceGrids.empty());
}

TEST_CASE("sourceGrids tracks the grids a statement reads", "[sql][deps]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    SqlRun run = engine.run("SELECT COUNT(*) FROM \"销售明细\"");
    REQUIRE(run.ok());
    CHECK(run.output.sourceGrids == std::vector<EntityId>{fixture.salesId});

    run = engine.run("SELECT COUNT(*) FROM \"销售明细\" s JOIN \"税率配置\" t");
    REQUIRE(run.ok());
    REQUIRE(run.output.sourceGrids.size() == 2);
    CHECK(run.output.sourceGrids.at(0) == fixture.salesId);
    CHECK(run.output.sourceGrids.at(1) == fixture.taxId);

    run = engine.run("SELECT * FROM (SELECT \"单价\" FROM \"销售明细\" WHERE \"已结算\" = 1) LIMIT 2");
    REQUIRE(run.ok());
    CHECK(run.output.sourceGrids == std::vector<EntityId>{fixture.salesId});

    // Repeated runs give the same stable order.
    const std::vector<EntityId> once = engine.run("SELECT * FROM \"税率配置\" t, \"销售明细\" s").output.sourceGrids;
    const std::vector<EntityId> twice = engine.run("SELECT * FROM \"税率配置\" t, \"销售明细\" s").output.sourceGrids;
    CHECK(once == twice);

    // No table, no dependency.
    run = engine.run("SELECT 1");
    REQUIRE(run.ok());
    CHECK(run.output.sourceGrids.empty());
}

TEST_CASE("Query tables participate and can join with normal tables", "[sql][querytable]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    SqlRun run = engine.run("SELECT \"分类\", \"总额\" FROM \"汇总结果\" ORDER BY rowid");
    INFO(run.error.message);
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 2);
    CHECK(ousia::sqltest::textAt(run, 0, 0) == "A");
    CHECK(ousia::sqltest::numberAt(run, 0, 1) == 11000);
    CHECK(ousia::sqltest::textAt(run, 1, 0) == "B");
    CHECK(ousia::sqltest::numberAt(run, 1, 1) == 2000);

    run = engine.run("SELECT COUNT(*), SUM(q.\"总额\") FROM \"销售明细\" s JOIN \"汇总结果\" q "
                     "ON q.\"分类\" = s.\"产品分类\" WHERE s.\"已结算\" = 1");
    REQUIRE(run.ok());
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 3);              // A twice + B once
    CHECK(ousia::sqltest::numberAt(run, 0, 1) == 24000);          // 2x11000 + 2000

    // A failed run or an empty result excludes the query table.
    ousia::sqltest::Fixture broken;
    auto failed = std::make_unique<core::QueryTable>(core::kInvalidId, broken.sheetMain, "坏表");
    auto& failedRef = broken.model.addObject(std::move(failed));
    broken.model.setQueryError(failedRef.id(), "boom");
    auto empty = std::make_unique<core::QueryTable>(core::kInvalidId, broken.sheetMain, "空结果");
    broken.model.addObject(std::move(empty));

    SqlQueryEngine engine2;
    REQUIRE(engine2.refreshSchema(broken.model));
    CHECK(findTable(engine2.tables(), "坏表", "2026明细::坏表") == nullptr);
    CHECK(findTable(engine2.tables(), "空结果", "2026明细::空结果") == nullptr);
    CHECK(engine2.run("SELECT * FROM \"坏表\"").error.kind == SqlErrorKind::NoSuchTable);
    CHECK(engine2.run("SELECT * FROM \"空结果\"").error.kind == SqlErrorKind::NoSuchTable);
}

TEST_CASE("Row limit truncates and settings apply from the next run", "[sql][limits]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    engine.setSettings(ousia::sql::SqlEngineSettings{3000, 3});
    SqlRun run = engine.run("SELECT \"产品分类\" FROM \"销售明细\" ORDER BY rowid");
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 3);
    CHECK(run.output.truncated);
    CHECK(textColumn(run, 0) == std::vector<std::string>{"A", "A", "B"});

    engine.setSettings(ousia::sql::SqlEngineSettings{3000, 4});
    run = engine.run("SELECT \"产品分类\" FROM \"销售明细\" ORDER BY rowid");
    REQUIRE(run.ok());
    CHECK(run.output.rows.size() == 4);
    CHECK_FALSE(run.output.truncated);
}

TEST_CASE("Error kinds: no such table/column, syntax, multi-statement", "[sql][errors]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    SqlRun run = engine.run("SELECT * FROM \"不存在\"");
    CHECK(run.error.kind == SqlErrorKind::NoSuchTable);
    CHECK(run.error.message.find("no such table") != std::string::npos);

    run = engine.run("SELECT \"不存在列\" FROM \"销售明细\"");
    CHECK(run.error.kind == SqlErrorKind::NoSuchTable);
    CHECK(run.error.message.find("no such column") != std::string::npos);

    run = engine.run("SELEC 1");
    CHECK(run.error.kind == SqlErrorKind::Syntax);
    CHECK_FALSE(run.error.message.empty());

    run = engine.run("");
    CHECK(run.error.kind == SqlErrorKind::Syntax);

    // Read-only multi-statement input is a syntax problem (one statement per
    // call), while a single trailing semicolon is fine.
    run = engine.run("SELECT 1; SELECT 2");
    CHECK(run.error.kind == SqlErrorKind::Syntax);
    run = engine.run("SELECT 1;");
    CHECK(run.ok());

    // Trailing comments and whitespace still count as a single statement.
    run = engine.run("SELECT 1; -- 剩余是注释\n");
    CHECK(run.ok());
    run = engine.run("SELECT 1 /* 尾注 */");
    CHECK(run.ok());
}

TEST_CASE("toQueryResult, error labels and qualified names", "[sql][misc]")
{
    CHECK(ousia::sql::sqlErrorLabel(SqlErrorKind::Syntax) == "语法错误");
    CHECK(ousia::sql::sqlErrorLabel(SqlErrorKind::ForbiddenWrite) == "仅支持只读查询");
    CHECK(ousia::sql::sqlErrorLabel(SqlErrorKind::NoSuchTable) == "表或列不存在");
    CHECK(ousia::sql::sqlErrorLabel(SqlErrorKind::Cycle) == "#SQL_CYCLE!");
    CHECK(ousia::sql::sqlErrorLabel(SqlErrorKind::Timeout) == "查询超时");
    CHECK(ousia::sql::sqlErrorLabel(SqlErrorKind::RowLimit) == "结果已截断");
    CHECK(ousia::sql::sqlErrorLabel(SqlErrorKind::None).empty());

    ousia::sqltest::Fixture fixture;
    CHECK(SqlQueryEngine::qualifiedName(fixture.model, fixture.salesId) == "2026明细::销售明细");
    CHECK(SqlQueryEngine::qualifiedName(fixture.model, core::kInvalidId).empty());

    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));
    const SqlRun run = engine.run("SELECT \"分类\" FROM \"汇总结果\" ORDER BY rowid LIMIT 1");
    REQUIRE(run.ok());
    const core::QueryResult asResult = run.output.toQueryResult();
    CHECK(asResult.columns == std::vector<std::string>{"分类"});
    REQUIRE(asResult.rows.size() == 1);
    CHECK(asResult.rows.at(0).at(0).text() == "A");
}
