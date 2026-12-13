#pragma once

#include "core/types/CellValue.h"

#include <cstdint>
#include <string>

namespace ousia::core {

// One cell of the sparse cell store.
//
// Formulas are a property of the column, not of the cell (doc 04 section
// 2.1): a data row cell of a formula column holds the result the engine
// computed, a cell of a data column the value the user entered, and header
// and footer cells always hold literal values. Which of these a cell is,
// Table::isComputed() tells.
struct Cell {
    CellValue value;
    // Content-pool ids; 0 = inherit / automatic.
    std::int32_t styleId = 0;
    std::int32_t formatId = 0;
    // Cell-level control overrides such as the pop-up menu options (control_json).
    std::string controlJson;

    // True when nothing distinguishes this cell from a never-touched one. Such
    // cells are removed from the sparse store.
    bool isBlank() const
    {
        return value.isEmpty() && styleId == 0 && formatId == 0 && controlJson.empty();
    }

    friend bool operator==(const Cell&, const Cell&) = default;
};

} // namespace ousia::core
