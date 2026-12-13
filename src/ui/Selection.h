#pragma once

#include "core/types/EntityId.h"

#include <QColor>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace ousia::ui {

// A rectangle of cells by visual position: row 0 / column 0 is the top-left
// cell of the table.
struct CellRange {
    int row1 = 0;
    int col1 = 0;
    int row2 = 0;
    int col2 = 0;

    static CellRange cell(int row, int col) { return CellRange{row, col, row, col}; }

    bool isValid() const { return row1 >= 0 && col1 >= 0 && row2 >= row1 && col2 >= col1; }
    int rowCount() const { return row2 - row1 + 1; }
    int colCount() const { return col2 - col1 + 1; }
    bool isSingleCell() const { return row1 == row2 && col1 == col2; }
    bool contains(int row, int col) const { return row >= row1 && row <= row2 && col >= col1 && col <= col2; }
    // Top-left first, whatever the order the corners were given in.
    CellRange normalized() const
    {
        return CellRange{std::min(row1, row2), std::min(col1, col2), std::max(row1, row2), std::max(col1, col2)};
    }
    CellRange united(const CellRange& other) const
    {
        return CellRange{std::min(row1, other.row1), std::min(col1, other.col1), std::max(row2, other.row2),
            std::max(col2, other.col2)};
    }

    friend bool operator==(const CellRange&, const CellRange&) = default;
};

// A cell range drawn as a coloured frame while a formula is edited: it marks
// where one reference of the formula points.
struct ReferenceHighlight {
    core::EntityId tableId = core::kInvalidId;
    CellRange range;
    QColor color;
    // The reference's slot in the formula, which its pill in the editor carries too.
    int slot = 0;
    // The reference being adjusted right now (its frame takes the handles).
    bool active = false;
};

// What the user selected: a place in one table, or objects on the canvas.
// Owned by the canvas controller; the inspector and the status bar read it.
struct SelectionState {
    // The table that has the focus: keyboard input, the chrome and the cell
    // range belong to it.
    core::EntityId activeTable = core::kInvalidId;
    // Cells of the active table; unset while the table is selected as a whole.
    std::optional<CellRange> cells;
    // The corner a drag started from; it stays put while the other corner moves.
    int anchorRow = 0;
    int anchorCol = 0;
    // The cell a typed character replaces.
    int currentRow = 0;
    int currentCol = 0;
    // Objects selected as a whole, tables included when picked by their handle.
    std::vector<core::EntityId> objects;

    bool hasTableFocus() const { return activeTable != core::kInvalidId; }
    bool isCellSelection() const { return hasTableFocus() && cells.has_value(); }

    void clear()
    {
        activeTable = core::kInvalidId;
        cells.reset();
        objects.clear();
    }
};

} // namespace ousia::ui
