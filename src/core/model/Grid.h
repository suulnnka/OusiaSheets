#pragma once

#include "core/types/CellValue.h"
#include "core/types/EntityId.h"

#include <string>

namespace ousia::core {

// Read-only view of a rectangular cell grid. Table (editable) and QueryTable
// (read-only SQL result) both implement it so that the formula engine, the SQL
// virtual tables and the canvas renderer can treat the two alike.
//
// Coordinates come in two flavours:
//   * positions (rowPos / colPos): 0-based visual index, rows top to bottom,
//     columns left to right. A row's position is also its number: the header
//     row is row 0 and the data rows are counted from 1;
//   * ids: stable identities. Tables use the stored row/column ids; query
//     tables have no stored ids and use the position + 1 as a pseudo id.
class Grid {
public:
    virtual ~Grid() = default;

    virtual EntityId id() const = 0;
    virtual const std::string& name() const = 0;
    virtual int rowCount() const = 0;
    virtual int colCount() const = 0;
    virtual bool isQueryTable() const = 0;

    // Position of an id, or -1 when the table has no such row/column.
    virtual int rowPos(EntityId rowId) const = 0;
    virtual int colPos(EntityId colId) const = 0;
    // Id at a position, or kInvalidId when out of range.
    virtual EntityId rowIdAt(int rowPos) const = 0;
    virtual EntityId colIdAt(int colPos) const = 0;

    // Header/footer counts already clamped to the current size: one header
    // row at the top (position 0) or none, and the footer rows at the bottom.
    virtual int headerRows() const = 0;
    virtual int footerRows() const = 0;
    virtual bool isRowHidden(int rowPos) const = 0;
    virtual bool isColHidden(int colPos) const = 0;
    // True for a column whose data rows are computed from a column formula.
    virtual bool isFormulaColumn(int /*colPos*/) const { return false; }

    virtual bool hasCell(int rowPos, int colPos) const = 0;
    // Effective value; a shared empty value for untouched or out-of-range cells.
    virtual const CellValue& valueAt(int rowPos, int colPos) const = 0;
    // Content-pool format id of the cell, 0 for automatic.
    virtual std::int32_t formatIdAt(int rowPos, int colPos) const = 0;
    // Column whose header row reads *title*, or kInvalidId.
    virtual EntityId columnByTitle(std::string_view title) const = 0;

    // First / one-past-last body row (the rows between header and footer).
    int firstBodyRow() const { return headerRows(); }
    int bodyRowCount() const { return rowCount() - headerRows() - footerRows(); }
    bool isBodyRow(int rowPos) const { return rowPos >= firstBodyRow() && rowPos < firstBodyRow() + bodyRowCount(); }
    // A cell whose value the formula engine computes: a body row of a formula
    // column. Such cells are read-only for the user (doc 04 section 2.1).
    bool isComputed(int rowPos, int colPos) const { return isBodyRow(rowPos) && isFormulaColumn(colPos); }
};

} // namespace ousia::core
