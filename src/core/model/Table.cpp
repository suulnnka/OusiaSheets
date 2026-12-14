#include "core/model/Table.h"

#include "core/model/Document.h" // CellKey
#include "core/util/ColumnLabel.h"
#include "core/util/Text.h"

#include <algorithm>
#include <iterator>
#include <memory>

namespace ousia::core {

namespace {

const CellValue& emptyValue()
{
    static const CellValue kEmpty;
    return kEmpty;
}

// Index of the axis entry with the given order key and id (keys are unique,
// the id check guards against stale index entries), or -1.
template <typename Axis>
int keyIndex(const std::vector<Axis>& axis, std::int64_t key, EntityId id)
{
    const auto it = std::lower_bound(axis.begin(), axis.end(), key,
        [](const Axis& item, std::int64_t searchKey) { return item.orderKey < searchKey; });
    if (it == axis.end() || it->orderKey != key || it->id != id) {
        return -1;
    }
    return static_cast<int>(it - axis.begin());
}

// Order key for a new entry inserted at *pos*. The gap buffer halves a gap
// per insertion; *renumber* is invoked when a gap is exhausted so that the
// result is computed afresh from the renumbered neighbours. Entries added
// above the first one continue downwards into negative keys, which int64 has
// room for.
template <typename Axis, typename Renumber>
std::int64_t insertionKey(std::vector<Axis>& axis, int pos, std::int64_t step, Renumber renumber)
{
    const int size = static_cast<int>(axis.size());
    if (size == 0) {
        return 0;
    }
    if (pos >= size) {
        return axis.back().orderKey + step;
    }
    if (pos == 0) {
        return axis.front().orderKey - step;
    }
    if (axis[static_cast<std::size_t>(pos)].orderKey - axis[static_cast<std::size_t>(pos) - 1].orderKey <= 1) {
        renumber();
    }
    const std::int64_t previous = axis[static_cast<std::size_t>(pos) - 1].orderKey;
    return previous + (axis[static_cast<std::size_t>(pos)].orderKey - previous) / 2;
}

// Moves [from, from + count) so that it starts at *to*, then gives the moved
// entries order keys that place them between their new neighbours.
template <typename Axis, typename Renumber>
void moveBlock(std::vector<Axis>& axis, std::unordered_map<EntityId, std::int64_t>& keys, int from,
    int count, int to, std::int64_t step, Renumber renumber)
{
    const int size = static_cast<int>(axis.size());
    from = std::clamp(from, 0, size);
    count = std::clamp(count, 0, size - from);
    if (count == 0) {
        return;
    }
    int target = to > from ? to - count : to;
    target = std::clamp(target, 0, size - count);
    if (target == from) {
        return;
    }

    std::vector<Axis> block(std::make_move_iterator(axis.begin() + from), std::make_move_iterator(axis.begin() + from + count));
    axis.erase(axis.begin() + from, axis.begin() + from + count);
    axis.insert(axis.begin() + target, std::make_move_iterator(block.begin()), std::make_move_iterator(block.end()));

    const bool hasPrevious = target > 0;
    const bool hasNext = target + count < size;
    auto assign = [&](std::int64_t previous, std::int64_t next) {
        const std::int64_t gap = next - previous;
        for (int i = 0; i < count; ++i) {
            Axis& item = axis[static_cast<std::size_t>(target + i)];
            item.orderKey = previous + gap * (i + 1) / (count + 1);
            keys[item.id] = item.orderKey;
        }
    };
    auto previousKey = [&] { return axis[static_cast<std::size_t>(target - 1)].orderKey; };
    auto nextKey = [&] { return axis[static_cast<std::size_t>(target + count)].orderKey; };

    if (!hasPrevious && !hasNext) {
        renumber();
    } else if (!hasPrevious) {
        // The block now starts the axis: its keys continue downwards below
        // the first remaining entry.
        const std::int64_t next = nextKey();
        for (int i = 0; i < count; ++i) {
            Axis& item = axis[static_cast<std::size_t>(i)];
            item.orderKey = next - step * (count - i);
            keys[item.id] = item.orderKey;
        }
    } else if (!hasNext) {
        // Above the last entry: the keys continue the sequence, each one
        // stepping past the entry before it.
        for (int i = 0; i < count; ++i) {
            Axis& item = axis[static_cast<std::size_t>(target + i)];
            item.orderKey = axis[static_cast<std::size_t>(target + i - 1)].orderKey + step;
            keys[item.id] = item.orderKey;
        }
    } else {
        if (nextKey() - previousKey() <= count) {
            renumber();
        }
        assign(previousKey(), nextKey());
    }
}

// Rebuilds the axis in the given order (a permutation of its ids) and renumbers it.
template <typename Axis, typename Renumber>
void reorder(std::vector<Axis>& axis, const std::vector<EntityId>& order, Renumber renumber)
{
    const int size = static_cast<int>(axis.size());
    if (static_cast<int>(order.size()) != size) {
        return;
    }
    std::unordered_map<EntityId, int> indexOf;
    indexOf.reserve(axis.size());
    for (int i = 0; i < size; ++i) {
        indexOf[axis[static_cast<std::size_t>(i)].id] = i;
    }
    std::vector<int> target(static_cast<std::size_t>(size), 0);
    std::vector<char> seen(static_cast<std::size_t>(size), 0);
    for (int i = 0; i < size; ++i) {
        const auto it = indexOf.find(order[static_cast<std::size_t>(i)]);
        if (it == indexOf.end() || seen[static_cast<std::size_t>(it->second)]) {
            return; // not a permutation: leave the axis untouched
        }
        seen[static_cast<std::size_t>(it->second)] = 1;
        target[static_cast<std::size_t>(i)] = it->second;
    }
    std::vector<Axis> next;
    next.reserve(axis.size());
    for (int i = 0; i < size; ++i) {
        next.push_back(std::move(axis[static_cast<std::size_t>(target[static_cast<std::size_t>(i)])]));
    }
    axis = std::move(next);
    renumber();
}

} // namespace

Table::Table(EntityId id, EntityId sheetId, std::string name)
    : CanvasObject(ObjectType::Table, id, sheetId, std::move(name))
{
}

void Table::syncBounds()
{
    double width = 0.0;
    double height = 0.0;
    for (const auto& column : cols) {
        if (!column.hidden) {
            width += column.width;
        }
    }
    for (const auto& row : rows) {
        if (!row.hidden) {
            height += row.height;
        }
    }
    setBounds(Rect{x(), y(), width, height});
}

int Table::rowPos(EntityId rowId) const
{
    const auto it = rowKeys_.find(rowId);
    return it == rowKeys_.end() ? -1 : keyIndex(rows, it->second, rowId);
}

int Table::colPos(EntityId colId) const
{
    const auto it = colKeys_.find(colId);
    return it == colKeys_.end() ? -1 : keyIndex(cols, it->second, colId);
}

EntityId Table::rowIdAt(int rowPos) const
{
    return rowPos >= 0 && rowPos < rowCount() ? rows[static_cast<std::size_t>(rowPos)].id : kInvalidId;
}

EntityId Table::colIdAt(int colPos) const
{
    return colPos >= 0 && colPos < colCount() ? cols[static_cast<std::size_t>(colPos)].id : kInvalidId;
}

int Table::headerRows() const
{
    return rows.empty() ? 0 : 1;
}

int Table::footerRows() const
{
    return std::clamp(options.footerRows, 0, std::max(0, rowCount() - headerRows()));
}

bool Table::isHeaderRow(EntityId rowId) const
{
    return !rows.empty() && rows.front().id == rowId;
}

bool Table::isRowHidden(int rowPos) const
{
    // The header row is always shown.
    return rowPos > kHeaderRow && rowPos < rowCount() && rows[static_cast<std::size_t>(rowPos)].hidden;
}

bool Table::isColHidden(int colPos) const
{
    return colPos >= 0 && colPos < colCount() && cols[static_cast<std::size_t>(colPos)].hidden;
}

bool Table::isFormulaColumn(int colPos) const
{
    return colPos >= 0 && colPos < colCount() && cols[static_cast<std::size_t>(colPos)].isFormula();
}

bool Table::hasCell(int rowPos, int colPos) const
{
    if (rowPos < 0 || rowPos >= rowCount() || colPos < 0 || colPos >= colCount()) {
        return false;
    }
    const Column& column = cols[static_cast<std::size_t>(colPos)];
    if (rowPos == kHeaderRow) {
        return !column.header.isBlank();
    }
    return rows[static_cast<std::size_t>(rowPos)].cells.count(column.id) != 0;
}

const CellValue& Table::valueAt(int rowPos, int colPos) const
{
    if (rowPos < 0 || rowPos >= rowCount() || colPos < 0 || colPos >= colCount()) {
        return emptyValue();
    }
    const Column& column = cols[static_cast<std::size_t>(colPos)];
    if (rowPos == kHeaderRow) {
        return column.header.value;
    }
    const auto& cells = rows[static_cast<std::size_t>(rowPos)].cells;
    const auto it = cells.find(column.id);
    return it == cells.end() ? emptyValue() : it->second.value;
}

std::int32_t Table::formatIdAt(int rowPos, int colPos) const
{
    if (rowPos < 0 || rowPos >= rowCount() || colPos < 0 || colPos >= colCount()) {
        return 0;
    }
    const Column& column = cols[static_cast<std::size_t>(colPos)];
    if (rowPos == kHeaderRow) {
        return column.header.formatId;
    }
    const auto& cells = rows[static_cast<std::size_t>(rowPos)].cells;
    const auto it = cells.find(column.id);
    return it == cells.end() ? 0 : it->second.formatId;
}

const Cell* Table::cell(EntityId rowId, EntityId colId) const
{
    const Column* column = this->column(colId);
    if (column == nullptr) {
        return nullptr;
    }
    if (isHeaderRow(rowId)) {
        return column->header.isBlank() ? nullptr : &column->header;
    }
    const int pos = rowPos(rowId);
    if (pos < 0) {
        return nullptr;
    }
    const auto& cells = rows[static_cast<std::size_t>(pos)].cells;
    const auto it = cells.find(colId);
    return it == cells.end() ? nullptr : &it->second;
}

Cell* Table::cell(EntityId rowId, EntityId colId)
{
    return const_cast<Cell*>(static_cast<const Table*>(this)->cell(rowId, colId));
}

const Table::Column* Table::column(EntityId colId) const
{
    const int pos = colPos(colId);
    return pos < 0 ? nullptr : &cols[static_cast<std::size_t>(pos)];
}

Table::Column* Table::column(EntityId colId)
{
    return const_cast<Column*>(static_cast<const Table*>(this)->column(colId));
}

Cell& Table::cellOrCreate(EntityId rowId, EntityId colId)
{
    Column* column = this->column(colId);
    if (column == nullptr) {
        // Unknown columns cannot be stored; hand back a scratch cell so
        // callers that ignore the result stay well-defined.
        static thread_local Cell kScratch;
        kScratch = Cell{};
        return kScratch;
    }
    if (isHeaderRow(rowId)) {
        return column->header;
    }
    const int pos = rowPos(rowId);
    if (pos < 0) {
        static thread_local Cell kScratch;
        kScratch = Cell{};
        return kScratch;
    }
    return rows[static_cast<std::size_t>(pos)].cells[colId];
}

void Table::pruneCell(EntityId rowId, EntityId colId)
{
    if (Column* column = this->column(colId); column != nullptr && isHeaderRow(rowId)) {
        if (column->header.isBlank()) {
            column->header = Cell{};
        }
        return;
    }
    const int pos = rowPos(rowId);
    if (pos < 0) {
        return;
    }
    auto& cells = rows[static_cast<std::size_t>(pos)].cells;
    const auto it = cells.find(colId);
    if (it != cells.end() && it->second.isBlank()) {
        cells.erase(it);
    }
}

void Table::eraseCell(EntityId rowId, EntityId colId)
{
    if (Column* column = this->column(colId); column != nullptr && isHeaderRow(rowId)) {
        column->header = Cell{};
        return;
    }
    const int pos = rowPos(rowId);
    if (pos >= 0) {
        rows[static_cast<std::size_t>(pos)].cells.erase(colId);
    }
}

std::vector<CellKey> Table::clearColumnValues(EntityId colId)
{
    std::vector<CellKey> emptied;
    for (Row& row : rows) {
        if (!isBodyRow(rowPos(row.id))) {
            continue; // header and footer cells keep their literal values
        }
        const auto it = row.cells.find(colId);
        if (it == row.cells.end() || it->second.value.isEmpty()) {
            continue;
        }
        it->second.value = CellValue{};
        if (it->second.isBlank()) {
            row.cells.erase(it);
        }
        emptied.push_back(CellKey{id(), row.id, colId});
    }
    return emptied;
}

std::unique_ptr<CanvasObject> Table::clone() const
{
    auto copy = std::make_unique<Table>(id(), sheetId(), name());
    copyCommonTo(*copy);
    copy->options = options;
    copy->sortRulesJson = sortRulesJson;
    copy->filterRulesJson = filterRulesJson;
    copy->conditionalRulesJson = conditionalRulesJson;
    copy->rows = rows;
    copy->cols = cols;
    copy->mergedRanges = mergedRanges;
    copy->rowKeys_ = rowKeys_;
    copy->colKeys_ = colKeys_;
    return copy;
}

std::vector<EntityId> Table::rowIds() const
{
    std::vector<EntityId> ids;
    ids.reserve(rows.size());
    for (const auto& row : rows) {
        ids.push_back(row.id);
    }
    return ids;
}

std::vector<EntityId> Table::colIds() const
{
    std::vector<EntityId> ids;
    ids.reserve(cols.size());
    for (const auto& column : cols) {
        ids.push_back(column.id);
    }
    return ids;
}

int Table::lastUsedRow() const
{
    for (int pos = rowCount() - 1; pos >= 0; --pos) {
        for (const auto& entry : rows[static_cast<std::size_t>(pos)].cells) {
            if (!entry.second.isBlank()) {
                return pos;
            }
        }
    }
    return -1;
}

EntityId Table::columnByTitle(std::string_view title) const
{
    for (const auto& column : cols) {
        const CellValue& header = column.header.value;
        if (header.type() == CellValueType::String && header.text() == title) {
            return column.id;
        }
    }
    return kInvalidId;
}

std::string Table::columnTitle(int colPos) const
{
    if (colPos < 0 || colPos >= colCount()) {
        return {};
    }
    const CellValue& value = cols[static_cast<std::size_t>(colPos)].header.value;
    if (value.isEmpty()) {
        return {};
    }
    return value.type() == CellValueType::String ? value.text() : value.toPlainString();
}

const MergedRange* Table::mergedRangeAt(int rowIndex, int colIndex) const
{
    for (const auto& range : mergedRanges) {
        const int r1 = this->rowPos(range.startRowId);
        const int r2 = this->rowPos(range.endRowId);
        const int c1 = colPos(range.startColId);
        const int c2 = colPos(range.endColId);
        if (r1 >= 0 && r2 >= r1 && c1 >= 0 && c2 >= c1 && rowIndex >= r1 && rowIndex <= r2 && colIndex >= c1 && colIndex <= c2) {
            return &range;
        }
    }
    return nullptr;
}

Table::Row& Table::appendRow(EntityId id, std::int64_t orderKey, double height)
{
    Row& row = rows.emplace_back();
    row.id = id;
    row.orderKey = orderKey;
    row.height = height;
    rowKeys_[id] = orderKey;
    return row;
}

Table::Column& Table::appendColumn(EntityId id, std::int64_t orderKey, double width)
{
    Column& column = cols.emplace_back();
    column.id = id;
    column.orderKey = orderKey;
    column.width = width;
    colKeys_[id] = orderKey;
    return column;
}

template <typename Axis>
void Table::renumber(std::vector<Axis>& axis, std::unordered_map<EntityId, std::int64_t>& keys)
{
    for (std::size_t i = 0; i < axis.size(); ++i) {
        axis[i].orderKey = static_cast<std::int64_t>(i) * kOrderKeyStep;
        keys[axis[i].id] = axis[i].orderKey;
    }
}

void Table::renumberRows()
{
    renumber(rows, rowKeys_);
}

void Table::renumberColumns()
{
    renumber(cols, colKeys_);
}

Table::Row& Table::insertRow(int pos, EntityId id)
{
    // The first row of an empty table is its header row; every other row goes
    // in at or below the header.
    pos = std::clamp(pos, rows.empty() ? kHeaderRow : kHeaderRow + 1, rowCount());
    const std::int64_t key = insertionKey(rows, pos, kOrderKeyStep, [this] { renumberRows(); });
    Row& row = *rows.insert(rows.begin() + pos, Row{});
    row.id = id;
    row.orderKey = key;
    row.height = options.defaultRowHeight;
    rowKeys_[id] = key;
    return row;
}

Table::Column& Table::insertColumn(int pos, EntityId id)
{
    pos = std::clamp(pos, 0, colCount());
    const std::int64_t key = insertionKey(cols, pos, kOrderKeyStep, [this] { renumberColumns(); });
    Column& column = *cols.insert(cols.begin() + pos, Column{});
    column.id = id;
    column.orderKey = key;
    column.width = options.defaultColWidth;
    colKeys_[id] = key;
    return column;
}

std::vector<EntityId> Table::eraseRows(int pos, int count)
{
    // The header row stays, whatever the range asks for.
    pos = std::clamp(pos, rows.empty() ? 0 : kHeaderRow + 1, rowCount());
    count = std::clamp(count, 0, rowCount() - pos);
    std::vector<EntityId> removed;
    removed.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const Row& row = rows[static_cast<std::size_t>(pos + i)];
        removed.push_back(row.id);
        rowKeys_.erase(row.id);
    }
    rows.erase(rows.begin() + pos, rows.begin() + pos + count);
    return removed;
}

std::vector<EntityId> Table::eraseColumns(int pos, int count)
{
    pos = std::clamp(pos, 0, colCount());
    count = std::clamp(count, 0, colCount() - pos);
    std::vector<EntityId> removed;
    removed.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const Column& column = cols[static_cast<std::size_t>(pos + i)];
        removed.push_back(column.id);
        colKeys_.erase(column.id);
    }
    cols.erase(cols.begin() + pos, cols.begin() + pos + count);
    return removed;
}

void Table::moveRows(int fromPos, int count, int toPos)
{
    if (rows.empty()) {
        return;
    }
    // A block of the data and footer rows moves among them; the header row
    // stays on top.
    fromPos = std::clamp(fromPos, kHeaderRow + 1, rowCount());
    count = std::clamp(count, 0, rowCount() - fromPos);
    toPos = std::clamp(toPos, kHeaderRow + 1, rowCount());
    moveBlock(rows, rowKeys_, fromPos, count, toPos, kOrderKeyStep, [this] { renumberRows(); });
}

void Table::moveColumns(int fromPos, int count, int toPos)
{
    moveBlock(cols, colKeys_, fromPos, count, toPos, kOrderKeyStep, [this] { renumberColumns(); });
}

void Table::reorderRows(const std::vector<EntityId>& rowIdsInOrder)
{
    // The header row stays first: an order that starts with another row is
    // not applied at all.
    if (!rows.empty() && (rowIdsInOrder.empty() || rowIdsInOrder.front() != rows.front().id)) {
        return;
    }
    reorder(rows, rowIdsInOrder, [this] { renumberRows(); });
}

void Table::reorderColumns(const std::vector<EntityId>& colIdsInOrder)
{
    reorder(cols, colIdsInOrder, [this] { renumberColumns(); });
}

void Table::eraseMergedIntersecting(int startRow, int startCol, int spanRows, int spanCols)
{
    std::erase_if(mergedRanges, [&](const MergedRange& range) {
        const int r1 = rowPos(range.startRowId);
        const int r2 = rowPos(range.endRowId);
        const int c1 = colPos(range.startColId);
        const int c2 = colPos(range.endColId);
        if (r1 < 0 || r2 < r1 || c1 < 0 || c2 < c1) {
            return true; // dangling after a structural change
        }
        return r1 <= startRow + spanRows - 1 && r2 >= startRow && c1 <= startCol + spanCols - 1 && c2 >= startCol;
    });
}

} // namespace ousia::core
