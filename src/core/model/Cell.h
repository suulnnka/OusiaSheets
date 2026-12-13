#pragma once

#include "core/types/CellValue.h"

#include <cstdint>
#include <string>

namespace ousia::core {

// One cell of the sparse cell store.
struct Cell {
    // Literal content. A value of type Formula marks a formula cell, in which
    // case `formula` / `formulaIr` hold the source and the compiled references.
    CellValue value;
    // Last evaluation result of the formula (unused for literal cells).
    CellValue cached;
    // Human-readable formula source without the leading '=' (cells.formula_source).
    std::string formula;
    // Compiled references as JSON (cells.formula_ir_json, doc 04 section 3.1).
    // Empty when the formula failed to compile; the cell then shows #SYNTAX!.
    std::string formulaIr;
    // Content-pool ids; 0 = inherit / automatic.
    std::int32_t styleId = 0;
    std::int32_t formatId = 0;
    // Cell-level control overrides such as the pop-up menu options (control_json).
    std::string controlJson;

    bool isFormula() const { return value.type() == CellValueType::Formula; }
    // What formulas, SQL and the canvas see: the literal value, or the cached
    // result for formula cells.
    const CellValue& effectiveValue() const { return isFormula() ? cached : value; }

    // True when nothing distinguishes this cell from a never-touched one. Such
    // cells are removed from the sparse store.
    bool isBlank() const
    {
        return value.isEmpty() && cached.isEmpty() && formula.empty() && formulaIr.empty()
            && styleId == 0 && formatId == 0 && controlJson.empty();
    }

    friend bool operator==(const Cell&, const Cell&) = default;
};

} // namespace ousia::core
