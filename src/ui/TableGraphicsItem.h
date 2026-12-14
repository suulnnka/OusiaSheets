#pragma once

#include "core/model/Grid.h"
#include "core/types/EntityId.h"
#include "ui/Selection.h"

#include <QGraphicsObject>
#include <QPointF>
#include <QRectF>

#include <cstdint>

#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace ousia::core {
class DocumentModel;
class QueryTable;
class Table;
} // namespace ousia::core

namespace ousia::ui {

// One table or query table on the canvas, painted as a single item (doc 02
// section 3.2): the cell area, its name above it and — while the pointer is
// over the table or the table is active — the detached tabs with the column
// letters and the row numbers. An active table also shows the handles that
// move it and add rows and columns.
//
// Item coordinates: (0, 0) is the top-left corner of the cell area, which is
// also what core::CanvasObject's bounds describe. Everything else lies above
// and to the left of it, at negative coordinates; pos() is set from the model.
//
// The item reads the model; it never changes it. What a click means is
// decided by the caller from hitTest().
class TableGraphicsItem : public QGraphicsObject {
    Q_OBJECT

public:
    // Sizes of the decorations, in item coordinates. The name has its own
    // row above the tabs; the band of the tabs stays reserved while they are
    // hidden, so that nothing moves when they appear.
    struct Chrome {
        double titleHeight = 30.0;       // the row with the table name (0 when the table shows no title)
        double axisHeight = 24.0;        // the column tabs
        double axisWidth = 44.0;         // the row tabs
        double gap = 5.0;                // between the table and its tabs, and between the tabs themselves
        double tableRadius = 6.0;        // the corners of the cell area
        double tabRadius = 5.0;          // the corners of a tab
        double handleRadius = 11.0;      // the (●) move handle, at the left of the name
        double columnHandleWidth = 15.0; // [=] next to the last column
        double columnHandleHeight = 34.0;
        double rowHandleHeight = 15.0;   // [||] below the last row
        double rowHandleWidth = 34.0;
        double cornerHandleRadius = 7.5; // [○] next to both
        double dividerTolerance = 5.0;   // how far from a boundary a click still resizes
        double dropArrowSize = 12.0;     // the v at the right of a strip cell
        double formulaBadgeWidth = 20.0; // the fx badge in the tab of a formula column
        double formulaBadgeHeight = 15.0;
    };

    enum class Zone : std::uint8_t {
        None,
        Cell,
        ColumnAxis,
        RowAxis,
        Title,
        MoveHandle,
        ColumnDivider, // the boundary right of Hit::col, in the column tabs
        RowDivider,    // the boundary below Hit::row, in the row tabs
        AddColumnHandle,
        AddRowHandle,
        AddCornerHandle,
        Frame,         // the table's own area outside the cells and controls: the gaps around it, the rest of the name row
        FormulaBadge,  // the fx badge in the tab of Hit::col, a formula column
    };

    // The control drawn inside a cell (PRD section 5), from the cell's controlJson.
    enum class Control : std::uint8_t { None, Checkbox, Stars, StepperUp, StepperDown, Popup, Slider };

    struct Hit {
        Zone zone = Zone::None;
        // The cell under the point (Zone::Cell); the row of a row strip cell
        // and the column of a column strip cell; for a divider the row or
        // column whose boundary it is.
        int row = -1;
        int col = -1;
        Control control = Control::None;

        bool isCell() const { return zone == Zone::Cell; }
    };

    TableGraphicsItem(const core::DocumentModel& document, core::Grid& grid, QGraphicsItem* parent = nullptr);
    ~TableGraphicsItem() override;

    const core::DocumentModel& document() const;
    core::Grid& grid() const;
    core::EntityId id() const { return grid_.id(); }
    // The model object as a table; null for a query table.
    core::Table* table() const;
    core::QueryTable* queryTable() const;

    // ---- state -------------------------------------------------------------------------
    // Rows, columns, sizes, flags or the table options changed: rebuilds the
    // geometry and repaints.
    void syncGeometry();
    // The table has the focus: it shows its tabs and handles.
    void setActive(bool active);
    bool isActive() const;
    // The pointer is over the table: the tabs with the column letters and row
    // numbers appear, detached from the table (doc 01 section 4.2).
    void setHovered(bool hovered);
    bool isHovered() const { return hovered_; }
    // Whether the tabs are showing: they come with the pointer, and go with
    // it, whether or not the table is the active one.
    bool showsTabs() const { return hovered_; }
    // The selected cells of this table, drawn as a blue frame with a fill; unset clears it.
    void setSelection(std::optional<CellRange> selection);
    // Where the references of the column formula being edited point.
    void setReferenceHighlights(const std::vector<ReferenceHighlight>& highlights);
    // Cells of formula columns that are still being computed show a small mark.
    void setPendingCells(const std::vector<CellRange>& pending);

    // ---- geometry ----------------------------------------------------------------------
    const Chrome& chrome() const;

    double rowTop(int row) const;    // top edge of the row; hidden rows have no height
    double rowHeight(int row) const; // 0 for a hidden row, negative when out of range
    double columnLeft(int col) const;
    double columnWidth(int col) const;
    bool isRowVisible(int row) const;
    bool isColumnVisible(int col) const;
    double contentWidth() const;  // over the visible columns
    double contentHeight() const; // over the visible rows

    QRectF cellAreaRect() const;
    // Everything that belongs to the table: the cell area, the band of its
    // tabs, the row of the name and — of an active table — the handles.
    QRectF frameRect() const;
    // The rectangle a cell occupies: a merged cell spans its whole range.
    QRectF cellRect(int row, int col) const;
    QRectF rangeRect(const CellRange& range) const;
    // The tab of column *col*, or of row *row*, while the tabs are showing.
    QRectF columnStripRect(int col) const;
    QRectF rowStripRect(int row) const;
    // The fx badge at the right of the tab of the formula column *col*: where
    // a click opens the column's formula. Empty for a data column, a query
    // table or hidden tabs.
    QRectF formulaBadgeRect(int col) const;
    // The row of the name of an active table (the handle included).
    QRectF titleRect() const;
    // Where the name is written; shown whenever the table shows a title.
    QRectF titleTextRect() const;
    // The band the tabs occupy while they show; empty otherwise.
    QRectF columnAxisRect() const;
    QRectF rowAxisRect() const;
    QRectF moveHandleRect() const;
    QRectF addColumnHandleRect() const;
    QRectF addRowHandleRect() const;
    QRectF addCornerHandleRect() const;

    // The row containing *y* / the column containing *x*; -1 outside.
    int rowAt(double y) const;
    int columnAt(double x) const;
    // First and last visible row / column overlapping the interval; {1, 0} when none does.
    std::pair<int, int> visibleRows(double y1, double y2) const;
    std::pair<int, int> visibleColumns(double x1, double x2) const;

    // What *local* belongs to. *visibleArea* is the part of the item that is
    // on screen (an empty rectangle means all of it); where frozen header
    // rows are pinned inside it, a point there hits them. The fx badge of a
    // formula column's tab is its own zone.
    Hit hitTest(const QPointF& local, const QRectF& visibleArea = QRectF()) const;

    // ---- painting ----------------------------------------------------------------------
    QRectF boundingRect() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

    // The text a cell shows: its value under the cell's format; "" for a
    // blank cell, the label for an error. Shared with export and the CLI.
    static QString displayText(const core::DocumentModel& document, const core::Grid& grid, int row, int col);

signals:
    // syncGeometry() changed the size of the item.
    void geometryChanged();

private:
    class Metrics;
    class CellPainter;

    const core::DocumentModel& document_;
    core::Grid& grid_;
    std::unique_ptr<Metrics> metrics_;
    Chrome chrome_{};
    bool active_ = false;
    bool hovered_ = false;
    std::optional<CellRange> selection_;
    std::vector<ReferenceHighlight> highlights_;
    std::vector<CellRange> pending_;
};

} // namespace ousia::ui
