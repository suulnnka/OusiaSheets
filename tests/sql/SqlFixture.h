#pragma once

#include "core/model/Document.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/types/CellValue.h"
#include "core/util/Clock.h"
#include "sql/SqlQueryEngine.h"

#include <string>
#include <vector>

namespace ousia::sqltest {

// Writes *values* into the cells of one grid row (left to right).
inline void setRow(core::DocumentModel& model, core::EntityId tableId, int rowPos,
    const std::vector<core::CellValue>& values)
{
    for (std::size_t c = 0; c < values.size(); ++c) {
        model.cellAtPos(tableId, rowPos, static_cast<int>(c)).value = values[c];
    }
}

// Removes every object of a sheet (used to drop the resetToNew starter table).
inline void clearSheet(core::DocumentModel& model, core::EntityId sheetId)
{
    std::vector<core::EntityId> ids;
    for (const auto& object : model.sheetById(sheetId)->objects) {
        ids.push_back(object->id());
    }
    for (const core::EntityId id : ids) {
        model.removeObject(id);
    }
}

// Shared fixture (doc 06 section 3.2 example data):
//   sheet "2026明细": 销售明细, 税率配置, 月度汇总 and the 汇总结果 query table
//   sheet "配置":     模板 (two header rows, footer, hidden + filtered rows,
//                      duplicate and empty header cells) and 类型表 (one cell
//                      of every value type)
struct Fixture {
    core::DocumentModel model;
    core::EntityId sheetMain = core::kInvalidId;   // "2026明细"
    core::EntityId sheetConfig = core::kInvalidId; // "配置"
    core::EntityId salesId = core::kInvalidId;     // 销售明细
    core::EntityId taxId = core::kInvalidId;       // 税率配置
    core::EntityId monthlyId = core::kInvalidId;   // 月度汇总
    core::EntityId templateId = core::kInvalidId;  // 模板
    core::EntityId typeId = core::kInvalidId;      // 类型表
    core::EntityId queryId = core::kInvalidId;     // 汇总结果 (QueryTable)

    Fixture()
    {
        model.resetToNew();
        sheetMain = model.sheets().front().id;
        model.renameSheet(sheetMain, "2026明细");
        clearSheet(model, sheetMain);
        sheetConfig = model.addSheet("配置").id;

        // ---- 销售明细: 产品分类 / 单价 / 数量 / 已结算 --------------------
        salesId = model.addTable(sheetMain, "销售明细", 40.0, 40.0, 5, 4).id();
        setRow(model, salesId, 0,
            {core::CellValue::text("产品分类"), core::CellValue::text("单价"), core::CellValue::text("数量"),
                core::CellValue::text("已结算")});
        setRow(model, salesId, 1,
            {core::CellValue::text("A"), core::CellValue::number(100), core::CellValue::number(60),
                core::CellValue::boolean(true)});
        setRow(model, salesId, 2,
            {core::CellValue::text("A"), core::CellValue::number(100), core::CellValue::number(50),
                core::CellValue::boolean(true)});
        setRow(model, salesId, 3,
            {core::CellValue::text("B"), core::CellValue::number(200), core::CellValue::number(10),
                core::CellValue::boolean(true)});
        setRow(model, salesId, 4,
            {core::CellValue::text("B"), core::CellValue::number(200), core::CellValue::number(40),
                core::CellValue::boolean(false)});

        // ---- 税率配置 -----------------------------------------------------
        taxId = model.addTable(sheetMain, "税率配置", 300.0, 40.0, 2, 1).id();
        setRow(model, taxId, 0, {core::CellValue::text("税率")});
        setRow(model, taxId, 1, {core::CellValue::number(0.13)});

        // ---- 月度汇总: 月份 / 收入 / 支出 ----------------------------------
        monthlyId = model.addTable(sheetMain, "月度汇总", 40.0, 240.0, 4, 3).id();
        setRow(model, monthlyId, 0,
            {core::CellValue::text("月份"), core::CellValue::text("收入"), core::CellValue::text("支出")});
        setRow(model, monthlyId, 1,
            {core::CellValue::text("2026-01"), core::CellValue::number(1000), core::CellValue::number(300)});
        setRow(model, monthlyId, 2,
            {core::CellValue::text("2026-02"), core::CellValue::number(1500), core::CellValue::number(200)});
        setRow(model, monthlyId, 3,
            {core::CellValue::text("2026-03"), core::CellValue::number(800), core::CellValue::number(500)});

        // ---- 汇总结果 (SQL query table, successful non-empty run) ---------
        auto queryTable = std::make_unique<core::QueryTable>(core::kInvalidId, sheetMain, "汇总结果");
        auto& attachedQuery = model.addObject(std::move(queryTable));
        queryId = attachedQuery.id();
        core::QueryResult queryResult;
        queryResult.columns = {"分类", "总额"};
        queryResult.rows = {
            {core::CellValue::text("A"), core::CellValue::number(11000)},
            {core::CellValue::text("B"), core::CellValue::number(2000)},
        };
        model.setQueryResult(attachedQuery.id(), std::move(queryResult));

        // ---- 模板: bands, hidden/filtered rows, header name quirks --------
        // Last header row wins: columns become 金额, 金额_2, C (empty header),
        // 数量. The first header row carries different text on purpose.
        // Body rows: position 2 (visible), 3 (hidden, holds the #DIV/0! cell
        // at B4), 4 (filtered out). Footer holds 合计 / 99.
        templateId = model.addTable(sheetConfig, "模板", 40.0, 40.0, 6, 4).id();
        model.tableById(templateId)->options.headerRows = 2;
        model.tableById(templateId)->options.footerRows = 1;
        setRow(model, templateId, 0,
            {core::CellValue::text("旧金额"), core::CellValue::text("旧金额"), core::CellValue::text("旧备注"),
                core::CellValue::text("备注列")});
        setRow(model, templateId, 1,
            {core::CellValue::text("金额"), core::CellValue::text("金额"), core::CellValue{},
                core::CellValue::text("数量")});
        setRow(model, templateId, 2,
            {core::CellValue::number(10), core::CellValue::number(20), core::CellValue::text("甲"),
                core::CellValue::number(7)});
        setRow(model, templateId, 3,
            {core::CellValue::number(40), core::CellValue::error(core::ErrorCode::DivByZero),
                core::CellValue::text("乙"), core::CellValue::number(8)});
        setRow(model, templateId, 4,
            {core::CellValue::number(30), core::CellValue{}, core::CellValue::text("丙"),
                core::CellValue::number(9)});
        setRow(model, templateId, 5,
            {core::CellValue::text("合计"), core::CellValue{}, core::CellValue::number(99), core::CellValue{}});
        model.setRowHidden(templateId, 3, true);
        model.setRowFilteredOut(templateId, 4, true);

        // ---- 类型表: one cell of every value type -------------------------
        typeId = model.addTable(sheetConfig, "类型表", 40.0, 320.0, 3, 12).id();
        setRow(model, typeId, 0,
            {core::CellValue::text("空值"), core::CellValue::text("整数"), core::CellValue::text("小数"),
                core::CellValue::text("大整数"), core::CellValue::text("超大整数"), core::CellValue::text("布尔"),
                core::CellValue::text("日期"), core::CellValue::text("日期时间"), core::CellValue::text("时长"),
                core::CellValue::text("文本"), core::CellValue::text("属性"), core::CellValue::text("混合")});
        core::CivilTime midnight;
        midnight.year = 2026;
        midnight.month = 3;
        midnight.day = 1;
        const std::int64_t midnightMs = core::unixMsFromCivil(midnight, 0);
        setRow(model, typeId, 1,
            {core::CellValue{}, core::CellValue::number(123), core::CellValue::number(1.5),
                core::CellValue::number(9007199254740992.0), core::CellValue::number(1e19),
                core::CellValue::boolean(true), core::CellValue::dateTime(midnightMs),
                core::CellValue::dateTime(midnightMs + 9 * 3600000 + 30 * 60000),
                core::CellValue::durationMs(5400000), core::CellValue::text("你好"),
                core::CellValue::json(R"({"a":1,"b":[2,3]})"), core::CellValue::number(1)});
        // Second row widens 小数 (int + real -> REAL) and 混合 (number + text -> TEXT).
        setRow(model, typeId, 2, {core::CellValue{}, core::CellValue{}, core::CellValue::number(2)});
        model.cellAtPos(typeId, 2, 11).value = core::CellValue::text("文字");
    }
};

// Two sheets that both own a table named 数据: the short name is ambiguous.
struct AmbiguousFixture {
    core::DocumentModel model;
    core::EntityId sheetA = core::kInvalidId;
    core::EntityId sheetB = core::kInvalidId;
    core::EntityId dataA = core::kInvalidId;
    core::EntityId dataB = core::kInvalidId;

    AmbiguousFixture()
    {
        model.resetToNew();
        sheetA = model.sheets().front().id;
        model.renameSheet(sheetA, "甲");
        clearSheet(model, sheetA);
        sheetB = model.addSheet("乙").id;
        dataA = model.addTable(sheetA, "数据", 0.0, 0.0, 2, 1).id();
        setRow(model, dataA, 0, {core::CellValue::text("值")});
        setRow(model, dataA, 1, {core::CellValue::number(1)});
        dataB = model.addTable(sheetB, "数据", 0.0, 0.0, 2, 1).id();
        setRow(model, dataB, 0, {core::CellValue::text("值")});
        setRow(model, dataB, 1, {core::CellValue::number(2)});
    }
};

// ---- result access helpers -------------------------------------------------

inline const core::CellValue& cell(const ousia::sql::SqlRun& run, int row, int col)
{
    return run.output.rows.at(static_cast<std::size_t>(row)).at(static_cast<std::size_t>(col));
}

inline double numberAt(const ousia::sql::SqlRun& run, int row, int col)
{
    return cell(run, row, col).number();
}

inline std::string textAt(const ousia::sql::SqlRun& run, int row, int col)
{
    return cell(run, row, col).text();
}

inline bool isNullAt(const ousia::sql::SqlRun& run, int row, int col)
{
    return cell(run, row, col).isEmpty();
}

} // namespace ousia::sqltest
