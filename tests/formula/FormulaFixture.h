#pragma once

#include "formula/FormulaEngine.h"

#include <string>
#include <string_view>

// A document with one 10 x 6 table without header bands, so that A1 is the
// cell at row 0 / column 0, and a formula engine on top of it.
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
        table->options.headerRows = 0;
        table->options.headerCols = 0;
        engine = std::make_unique<ousia::formula::FormulaEngine>(model, settings);
        engine->loadCustomFunctions();
    }

    ousia::core::CellKey key(int row, int col) const
    {
        return ousia::core::CellKey{tableId, table->rowIdAt(row), table->colIdAt(col)};
    }

    void setValue(int row, int col, double value)
    {
        model.cellAtPos(tableId, row, col).value = ousia::core::CellValue::number(value);
    }

    void setText(int row, int col, std::string_view text)
    {
        model.cellAtPos(tableId, row, col).value = ousia::core::CellValue::text(std::string(text));
    }

    // Installs a formula and recomputes it. False when it does not compile.
    bool setFormula(int row, int col, std::string_view source)
    {
        std::string error;
        lastError.clear();
        const bool ok = engine->setFormula(key(row, col), source, &error);
        lastError = error;
        engine->recalc({key(row, col)});
        return ok;
    }

    // Installs a formula without recomputing anything.
    void setFormulaRaw(int row, int col, std::string_view source)
    {
        std::string error;
        engine->setFormula(key(row, col), source, &error);
    }

    ousia::core::CellValue value(int row, int col) const { return table->valueAt(row, col); }

    std::string formulaText(int row, int col) const { return engine->renderSource(key(row, col)); }
};
