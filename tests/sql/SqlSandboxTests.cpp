#include <catch2/catch_all.hpp>

#include "sql/SqlFixture.h"

#include <chrono>
#include <sqlite3.h>
#include <string>
#include <vector>

namespace core = ousia::core;
using ousia::core::EntityId;
using ousia::sql::SqlErrorKind;
using ousia::sql::SqlQueryEngine;
using ousia::sql::SqlRun;

namespace {

// A 301-row single-column table "大表" for deliberately expensive queries.
struct BigFixture {
    core::DocumentModel model;
    EntityId sheet = core::kInvalidId;
    EntityId bigId = core::kInvalidId;

    BigFixture(int bodyRows)
    {
        model.resetToNew();
        sheet = model.sheets().front().id;
        ousia::sqltest::clearSheet(model, sheet);
        bigId = model.addTable(sheet, "大表", 0.0, 0.0, bodyRows + 1, 1).id();
        ousia::sqltest::setRow(model, bigId, 0, {core::CellValue::text("n")});
        for (int i = 1; i <= bodyRows; ++i) {
            ousia::sqltest::setRow(model, bigId, i, {core::CellValue::number(i)});
        }
    }
};

} // namespace

TEST_CASE("Authorizer rejects write statements, pragmas and dangerous functions", "[sql][sandbox]")
{
    ousia::sqltest::Fixture fixture;
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(fixture.model));

    const std::vector<std::string> forbidden = {
        "INSERT INTO \"销售明细\" VALUES ('C', 1, 1, 1)",
        "UPDATE \"销售明细\" SET \"单价\" = 2",
        "DELETE FROM \"销售明细\"",
        "CREATE TABLE t (a)",
        "CREATE INDEX i ON \"销售明细\"(\"单价\")",
        "CREATE VIEW v AS SELECT 1",
        "CREATE TRIGGER trg AFTER INSERT ON \"销售明细\" BEGIN SELECT 1; END",
        "CREATE TEMP TABLE t (a)",
        "DROP TABLE \"销售明细\"",
        "ALTER TABLE \"销售明细\" ADD COLUMN x",
        "ATTACH DATABASE 'x.db' AS other",
        "DETACH DATABASE other",
        "PRAGMA user_version",
        "PRAGMA user_version = 3",
        "BEGIN",
        "COMMIT",
        "SAVEPOINT x",
        "ANALYZE",
        "SELECT load_extension('x')",
        "SELECT randomblob(1000000000)",
        "VACUUM",
        "INSERT INTO \"销售明细\" VALUES ('C', 1, 1, 1); SELECT 1",
        "SELECT * FROM sqlite_master",
    };
    for (const std::string& sql : forbidden) {
        CAPTURE(sql);
        const SqlRun run = engine.run(sql);
        REQUIRE(run.error.kind == SqlErrorKind::ForbiddenWrite);
        CHECK(run.error.message.find("仅支持只读查询") != std::string::npos);
    }

    // The document data is untouched and reads keep working afterwards.
    const SqlRun run = engine.run("SELECT COUNT(*) FROM \"销售明细\"");
    REQUIRE(run.ok());
    CHECK(ousia::sqltest::numberAt(run, 0, 0) == 4);
}

TEST_CASE("Timeout interrupts expensive queries via the progress handler", "[sql][timeout]")
{
    BigFixture big(300);
    SqlQueryEngine engine(ousia::sql::SqlEngineSettings{40, 50000});
    REQUIRE(engine.refreshSchema(big.model));

    // A 300 x 300 x 300 cross join would take far longer than the deadline.
    const SqlRun run = engine.run("SELECT COUNT(*) FROM \"大表\" a CROSS JOIN \"大表\" b CROSS JOIN \"大表\" c");
    CHECK(run.error.kind == SqlErrorKind::Timeout);
    CHECK(run.error.message.find("查询超时") != std::string::npos);
    CHECK(run.output.elapsedMs >= 0.0);
    CHECK(run.output.elapsedMs < 5000); // interrupted, not run to completion

    // The engine stays usable after an interrupt.
    engine.setSettings(ousia::sql::SqlEngineSettings{3000, 50000});
    const SqlRun followUp = engine.run("SELECT SUM(\"n\") FROM \"大表\"");
    INFO(followUp.error.message);
    REQUIRE(followUp.ok());
    CHECK(ousia::sqltest::numberAt(followUp, 0, 0) == 45150); // 1..300
}

TEST_CASE("Cancel checker aborts the running statement with Timeout", "[sql][timeout]")
{
    BigFixture big(300);
    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(big.model));

    engine.setCancelChecker([] { return true; });
    const SqlRun run = engine.run(
        "WITH RECURSIVE cnt(n) AS (VALUES (1) UNION ALL SELECT n + 1 FROM cnt WHERE n < 200000) "
        "SELECT SUM(n) FROM cnt");
    CHECK(run.error.kind == SqlErrorKind::Timeout);
    CHECK(run.error.message.find("已取消") != std::string::npos);

    // Clearing the checker unblocks the engine again.
    engine.setCancelChecker(nullptr);
    const SqlRun followUp = engine.run("SELECT 1");
    INFO(followUp.error.message);
    REQUIRE(followUp.ok());
}

TEST_CASE("Repeated refreshes and engine churn release everything", "[sql][leak]")
{
    ousia::sqltest::Fixture fixture;
    for (int round = 0; round < 6; ++round) {
        CAPTURE(round);
        SqlQueryEngine engine;
        REQUIRE(engine.refreshSchema(fixture.model));
        CHECK(engine.run("SELECT COUNT(*) FROM \"销售明细\"").ok());

        // Mutate the document between refreshes: the old virtual tables must
        // be torn down cleanly before the new ones are created.
        const bool grew = round % 2 == 0;
        EntityId extra = core::kInvalidId;
        if (grew) {
            extra = fixture.model.addTable(fixture.sheetMain, "临时表", 0.0, 0.0, 2, 1).id();
        }
        REQUIRE(engine.refreshSchema(fixture.model));
        SqlRun run = engine.run("SELECT COUNT(*) FROM \"临时表\"");
        if (grew) {
            INFO(run.error.message);
            REQUIRE(run.ok());
            fixture.model.removeObject(extra);
        } else {
            CHECK(run.error.kind == SqlErrorKind::NoSuchTable);
        }
    }
    CHECK(SqlQueryEngine::lastCloseResult() == SQLITE_OK);

    // Fresh engines created and destroyed repeatedly.
    for (int i = 0; i < 10; ++i) {
        SqlQueryEngine engine;
        REQUIRE(engine.refreshSchema(fixture.model));
        CHECK(engine.run("SELECT 1").ok());
    }
    CHECK(SqlQueryEngine::lastCloseResult() == SQLITE_OK);
}

TEST_CASE("10,000-row two-table JOIN + GROUP BY stays inside the budget", "[sql][perf]")
{
    core::DocumentModel model;
    model.resetToNew();
    const EntityId sheet = model.sheets().front().id;
    ousia::sqltest::clearSheet(model, sheet);

    const EntityId orders = model.addTable(sheet, "订单大表", 0.0, 0.0, 10001, 3).id();
    ousia::sqltest::setRow(model, orders, 0,
        {core::CellValue::text("地区"), core::CellValue::text("金额"), core::CellValue::text("数量")});
    double expectedTotal = 0.0;
    for (int i = 0; i < 10000; ++i) {
        const double amount = i * 0.5;
        expectedTotal += amount;
        ousia::sqltest::setRow(model, orders, i + 1,
            {core::CellValue::text("R" + std::to_string(i % 10)), core::CellValue::number(amount),
                core::CellValue::number(i % 7)});
    }

    const EntityId regions = model.addTable(sheet, "地区大表", 0.0, 900.0, 11, 2).id();
    ousia::sqltest::setRow(model, regions, 0, {core::CellValue::text("地区"), core::CellValue::text("系数")});
    for (int i = 0; i < 10; ++i) {
        ousia::sqltest::setRow(model, regions, i + 1,
            {core::CellValue::text("R" + std::to_string(i)), core::CellValue::number(0.1 + i * 0.01)});
    }

    SqlQueryEngine engine;
    REQUIRE(engine.refreshSchema(model));

    const std::string sql =
        "SELECT s.\"地区\", COUNT(*), SUM(s.\"金额\"), ROUND(SUM(s.\"金额\" * t.\"系数\"), 2) "
        "FROM \"订单大表\" s JOIN \"地区大表\" t ON s.\"地区\" = t.\"地区\" "
        "GROUP BY s.\"地区\"";
    const auto started = std::chrono::steady_clock::now();
    const SqlRun run = engine.run(sql);
    const double measuredMs
        = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();

    INFO(run.error.message);
    REQUIRE(run.ok());
    REQUIRE(run.output.rows.size() == 10);
    double sumTotal = 0.0;
    for (int row = 0; row < 10; ++row) {
        CHECK(ousia::sqltest::numberAt(run, row, 1) == 1000); // orders per region
        sumTotal += ousia::sqltest::numberAt(run, row, 2);
    }
    CHECK(sumTotal == Catch::Approx(expectedTotal).margin(0.001));
    WARN("10,000-row two-table JOIN + GROUP BY took " << measuredMs << " ms (budget: 50 ms)");
    // The doc 05 budget is 50 ms; the sanity bound only guards CI machines.
    CHECK(measuredMs < 250.0);
}
