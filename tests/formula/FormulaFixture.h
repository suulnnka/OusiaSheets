#pragma once

#include "formula/FormulaEngine.h"

#include <string>
#include <string_view>

// A document with one table "数据" of 10 rows and 6 columns, and a formula
// engine on top of it. The first row is a header row: A1 is the header of
// column A, and its first data row is row 2. The headers of the first four
// columns name them in formulas (doc 04 section 2.2); column E has no title
// and is named by its letter, column F's title needs brackets.
struct FormulaFixture {
    ousia::core::DocumentModel model;
    std::unique_ptr<ousia::formula::FormulaEngine> engine;
    ousia::core::EntityId sheetId = ousia::core::kInvalidId;
    ousia::core::EntityId tableId = ousia::core::kInvalidId;
    ousia::core::Table* table = nullptr;
    // Why the last setFormula() refused its source.
    std::string lastError;

    explicit FormulaFixture(ousia::formula::EngineSettings settings = {})
    {
        model.resetToNew();
        sheetId = model.sheets().front().id;
        table = &model.addTable(sheetId, "数据", 0.0, 0.0, 10, 6);
        tableId = table->id();
        table->options.headerRows = 1;
        table->options.headerCols = 0;
        setTitle(0, "数量");
        setTitle(1, "单价");
        setTitle(2, "金额");
        setTitle(3, "余额");
        setTitle(5, "含 空格");
        engine = std::make_unique<ousia::formula::FormulaEngine>(model, settings);
        engine->loadCustomFunctions();
    }

    ousia::core::ColumnKey column(int col) const
    {
        return ousia::core::ColumnKey{tableId, table->colIdAt(col)};
    }

    ousia::core::CellKey key(int row, int col) const
    {
        return ousia::core::CellKey{tableId, table->rowIdAt(row), table->colIdAt(col)};
    }

    void setTitle(int col, std::string_view title)
    {
        table->cellOrCreate(table->rowIdAt(0), table->colIdAt(col)).value = ousia::core::CellValue::text(std::string(title));
    }

    void setValue(int row, int col, double value)
    {
        table->cellOrCreate(table->rowIdAt(row), table->colIdAt(col)).value = ousia::core::CellValue::number(value);
    }

    void setText(int row, int col, std::string_view text)
    {
        table->cellOrCreate(table->rowIdAt(row), table->colIdAt(col)).value = ousia::core::CellValue::text(std::string(text));
    }

    // Gives the column *col* a formula and recomputes what it makes out of
    // date. False when the formula does not compile; it is stored all the same
    // and its data rows show #SYNTAX!.
    bool setFormula(int col, std::string_view source)
    {
        std::string error;
        lastError.clear();
        // What the data rows held gives way to what the formula computes.
        model.noteCells(tableId, table->clearColumnValues(table->colIdAt(col)));
        const bool ok = engine->setColumnFormula(column(col), source, &error);
        lastError = error;
        engine->recalc({});
        return ok;
    }

    // Takes the formula of the column *col* away: a data column again, without values.
    void clearFormula(int col)
    {
        engine->clearColumnFormula(column(col));
        engine->recalc({});
    }

    // Writes a value and recomputes what reads the cell.
    void edit(int row, int col, double value)
    {
        setValue(row, col, value);
        engine->recalc({key(row, col)});
    }

    ousia::core::CellValue value(int row, int col) const { return table->valueAt(row, col); }

    std::string formulaText(int col) const { return engine->renderSource(column(col)); }
};
