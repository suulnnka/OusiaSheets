#pragma once

#include "core/model/CanvasObject.h"
#include "core/model/Cell.h"
#include "core/model/Grid.h"
#include "core/model/Style.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ousia::core {

// A rectangle of cells that displays as one (merged_ranges).
struct MergedRange {
    EntityId id = kInvalidId;
    EntityId startRowId = kInvalidId;
    EntityId startColId = kInvalidId;
    EntityId endRowId = kInvalidId;
    EntityId endColId = kInvalidId;

    friend bool operator==(const MergedRange&, const MergedRange&) = default;
};

// Table, row and column id of one cell (Document.h).
struct CellKey;

// An editable table on the canvas: one header row, gap-ordered rows and
// columns with stable ids, and a sparse cell store (doc 03 section 2).
//
// Row/column bookkeeping (ids, order keys, the id -> order-key index) is owned
// by this class; use its structure methods rather than editing `rows` /
// `cols` order keys by hand. Cells inside `Row::cells` may be written
// directly; report such writes with DocumentModel::noteCells().
//
// The header row is the first row (position 0, row number 0) and always
// exactly one row: it cannot be removed, moved or hidden, and no row is
// inserted above it. Its cells are not data — each column keeps its own
// header cell in Column::header, apart from the data cells, and the `cells`
// map of the header row itself stays empty. Iterating `Row::cells` therefore
// walks the data rows only; the accessors below (cell(), cellOrCreate(),
// valueAt(), ...) reach the header cells as well.
class Table : public CanvasObject, public Grid {
public:
    // Position and number of the header row.
    static constexpr int kHeaderRow = 0;
    static constexpr int kMaxFooterRows = 5;
    // Spacing between neighbouring order keys; a gap is split in half per
    // insertion and the table is renumbered once a gap is exhausted.
    static constexpr std::int64_t kOrderKeyStep = 65536;

    struct Options {
        int footerRows = 0;
        bool freezeHeaderRows = false;
        bool showTitle = true;
        bool alternatingRows = true;
        double defaultRowHeight = 26.0;
        double defaultColWidth = 108.0;
        TableTheme theme;

        friend bool operator==(const Options&, const Options&) = default;
    };

    struct Column {
        EntityId id = kInvalidId;
        std::int64_t orderKey = 0;
        double width = 108.0;
        bool hidden = false;
        std::int32_t styleId = 0;
        // Column formula (doc 04 section 2.1, table_cols.formula_*): the source
        // without the leading '=' and the compiled references. An empty source
        // makes the column a data column whose cells the user fills in.
        std::string formulaSource;
        std::string formulaIr;
        // The cell of the header row (row 0): what the column is called, with
        // its own style and format. Stored apart from the data cells
        // (header_cells) and never touched by the column formula.
        Cell header;

        bool isFormula() const { return !formulaSource.empty(); }
    };

    struct Row {
        EntityId id = kInvalidId;
        std::int64_t orderKey = 0;
        double height = 26.0;
        bool hidden = false;
        bool filteredOut = false;
        std::int32_t styleId = 0;
        // Keyed by column id; only cells that differ from a blank one exist.
        std::unordered_map<EntityId, Cell> cells;
    };

    Table(EntityId id, EntityId sheetId, std::string name);

    // CanvasObject
    std::string displayText() const override { return name(); }
    // Width/height follow the visible rows and columns.
    void syncBounds() override;
    std::unique_ptr<CanvasObject> clone() const override;

    // Grid
    EntityId id() const override { return CanvasObject::id(); }
    const std::string& name() const override { return CanvasObject::name(); }
    int rowCount() const override { return static_cast<int>(rows.size()); }
    int colCount() const override { return static_cast<int>(cols.size()); }
    bool isQueryTable() const override { return false; }
    int rowPos(EntityId rowId) const override;
    int colPos(EntityId colId) const override;
    EntityId rowIdAt(int rowPos) const override;
    EntityId colIdAt(int colPos) const override;
    int headerRows() const override;
    int footerRows() const override;
    bool isRowHidden(int rowPos) const override;
    bool isColHidden(int colPos) const override;
    bool isFormulaColumn(int colPos) const override;
    bool hasCell(int rowPos, int colPos) const override;
    const CellValue& valueAt(int rowPos, int colPos) const override;
    std::int32_t formatIdAt(int rowPos, int colPos) const override;

    Options options;
    // Opaque to the core; interpreted by the app layer (tables.*_json).
    std::string sortRulesJson = "[]";
    std::string filterRulesJson = "[]";
    std::string conditionalRulesJson = "[]";

    std::vector<Row> rows; // visual order (ascending orderKey); rows[0] is the header row
    std::vector<Column> cols;
    std::vector<MergedRange> mergedRanges;

    // --- lookups ---------------------------------------------------------------------
    // Whether *rowId* is the header row.
    bool isHeaderRow(EntityId rowId) const;
    // The cell of a column, the header row included; null for a blank cell or
    // an unknown row or column.
    const Cell* cell(EntityId rowId, EntityId colId) const;
    Cell* cell(EntityId rowId, EntityId colId);
    const Column* column(EntityId colId) const;
    Column* column(EntityId colId);
    // Cell at a position, created on demand (does not record a change). A
    // header cell is the column's own; it is blank, not absent, once emptied.
    Cell& cellOrCreate(EntityId rowId, EntityId colId);
    // Drops the cell when it is blank (keeps the store sparse).
    void pruneCell(EntityId rowId, EntityId colId);
    // Removes the cell regardless of its content.
    void eraseCell(EntityId rowId, EntityId colId);

    std::vector<EntityId> rowIds() const;
    std::vector<EntityId> colIds() const;
    // Last row (body or footer) holding any data content; -1 for an empty table.
    int lastUsedRow() const;
    // Column whose header row reads *title*, or kInvalidId.
    EntityId columnByTitle(std::string_view title) const;
    // Text of the header cell of a column ("" without a title).
    std::string columnTitle(int colPos) const;
    const MergedRange* mergedRangeAt(int rowIndex, int colIndex) const;

    // Empties the data row cells of *colId*, keeping style and format: what
    // turning the column into a formula column, or clearing its formula,
    // does with values the column no longer shows. Returns the emptied cells.
    std::vector<CellKey> clearColumnValues(EntityId colId);

    // --- structure mutation (unrecorded; used by DocumentModel and the loader) -----
    Row& appendRow(EntityId id, std::int64_t orderKey, double height);
    Column& appendColumn(EntityId id, std::int64_t orderKey, double width);
    // Inserts a row/column at a visual position (size() appends). The order
    // key is chosen by the gap buffer; the table may be renumbered. A row
    // goes in at or below the header row, never above it.
    Row& insertRow(int pos, EntityId id);
    Column& insertColumn(int pos, EntityId id);
    // Removes rows/columns at a visual position; the header row stays.
    std::vector<EntityId> eraseRows(int pos, int count);
    std::vector<EntityId> eraseColumns(int pos, int count);
    // Moves [fromPos, fromPos + count) so that it starts at *toPos* afterwards.
    // The header row is not moved.
    void moveRows(int fromPos, int count, int toPos);
    void moveColumns(int fromPos, int count, int toPos);
    // Restores a given visual order (sorting): renumbers the whole table. The
    // order has to keep the header row first, or the rows stay as they are.
    void reorderRows(const std::vector<EntityId>& rowIdsInOrder);
    void reorderColumns(const std::vector<EntityId>& colIdsInOrder);
    void renumberRows();
    void renumberColumns();
    // Removes merged ranges that intersect a position rectangle.
    void eraseMergedIntersecting(int rowPos, int colPos, int rowCount, int colCount);

private:
    template <typename Axis>
    static void renumber(std::vector<Axis>& axis, std::unordered_map<EntityId, std::int64_t>& keys);

    std::unordered_map<EntityId, std::int64_t> rowKeys_;
    std::unordered_map<EntityId, std::int64_t> colKeys_;
};

} // namespace ousia::core
