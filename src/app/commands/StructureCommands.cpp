#include "app/commands/Commands.h"

#include "core/model/Document.h"
#include "core/model/Table.h"
#include "formula/FormulaEngine.h"

#include <algorithm>
#include <utility>

namespace ousia::app {
namespace {

constexpr std::uint64_t kSaltResizeRows = 0x51E12057ull;
constexpr std::uint64_t kSaltResizeColumns = 0x51E12C01ull;

std::uint64_t mixInto(std::uint64_t hash, std::uint64_t value)
{
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
    return hash * 0xC2B2AE3D27D4EB4Full;
}

std::uint64_t hashId(std::uint64_t salt, std::uint64_t value)
{
    std::uint64_t hash = mixInto(salt, value);
    return hash != 0 ? hash : salt;
}

// Reports a batch of column ids the way DocumentModel::insertColumns does
// (there is no noteColumns helper on the model).
void noteColumns(core::DocumentModel& model, core::EntityId tableId, const std::vector<core::EntityId>& colIds)
{
    core::DocumentChangeEvent event = core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::ColsChanged, tableId);
    event.colIds = colIds;
    model.note(event);
}

// Re-creates rows under their former ids, unrecorded, the way the model's own
// insertRows would (gap-buffer order keys, default height), and reports the
// change the same way: the rows as inserted, and every row when the insertion
// renumbered the table.
void insertRowsWithIds(CommandContext& ctx, core::EntityId tableId, int pos, const std::vector<core::EntityId>& ids)
{
    core::Table* table = ctx.model.tableById(tableId);
    if (table == nullptr || ids.empty()) {
        return;
    }
    // A renumbering rewrites every order key; detect it through a row that
    // already existed, exactly like DocumentModel::insertRows does.
    const bool hadRows = !table->rows.empty();
    const core::EntityId probeId = hadRows ? table->rows.back().id : core::kInvalidId;
    const std::int64_t probeKey = hadRows ? table->rows.back().orderKey : 0;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        table->insertRow(pos + static_cast<int>(i), ids[i]);
    }
    table->syncBounds();
    const int probePos = probeId != core::kInvalidId ? table->rowPos(probeId) : -1;
    const bool renumbered = probePos >= 0 && table->rows[static_cast<std::size_t>(probePos)].orderKey != probeKey;
    if (renumbered) {
        ctx.model.noteRows(tableId, table->rowIds());
    }
    ctx.model.noteRowsInserted(tableId, ids);
}

void insertColumnsWithIds(CommandContext& ctx, core::EntityId tableId, int pos, const std::vector<core::EntityId>& ids)
{
    core::Table* table = ctx.model.tableById(tableId);
    if (table == nullptr || ids.empty()) {
        return;
    }
    const bool hadCols = !table->cols.empty();
    const core::EntityId probeId = hadCols ? table->cols.back().id : core::kInvalidId;
    const std::int64_t probeKey = hadCols ? table->cols.back().orderKey : 0;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        table->insertColumn(pos + static_cast<int>(i), ids[i]);
    }
    table->syncBounds();
    const int probePos = probeId != core::kInvalidId ? table->colPos(probeId) : -1;
    const bool renumbered = probePos >= 0 && table->cols[static_cast<std::size_t>(probePos)].orderKey != probeKey;
    if (renumbered) {
        noteColumns(ctx.model, tableId, table->colIds());
    }
    ctx.model.noteColumnsInserted(tableId, ids);
}

// Merged ranges that touch [pos, pos + count) on one axis.
std::vector<core::MergedRange> capturedRangesTouching(core::Table& table, bool rows, int pos, int count)
{
    std::vector<core::MergedRange> captured;
    for (const core::MergedRange& range : table.mergedRanges) {
        const int r1 = table.rowPos(range.startRowId);
        const int r2 = table.rowPos(range.endRowId);
        const int c1 = table.colPos(range.startColId);
        const int c2 = table.colPos(range.endColId);
        if (r1 < 0 || r2 < r1 || c1 < 0 || c2 < c1) {
            continue;
        }
        const bool touches = rows ? (r2 >= pos && r1 <= pos + count - 1) : (c2 >= pos && c1 <= pos + count - 1);
        if (touches) {
            captured.push_back(range);
        }
    }
    return captured;
}

// Puts captured ranges back verbatim (ids included) and reports the change.
void restoreMergedRanges(CommandContext& ctx, core::EntityId tableId, const std::vector<core::MergedRange>& captured)
{
    core::Table* table = ctx.model.tableById(tableId);
    if (table == nullptr || captured.empty()) {
        return;
    }
    for (const core::MergedRange& range : captured) {
        const bool present = std::any_of(table->mergedRanges.begin(), table->mergedRanges.end(),
            [&range](const core::MergedRange& existing) { return existing.id == range.id; });
        if (!present) {
            table->mergedRanges.push_back(range);
        }
    }
    ctx.model.note(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::MergedRangesChanged, tableId));
}

} // namespace

// ---- InsertRowsCommand ----------------------------------------------------------------------

InsertRowsCommand::InsertRowsCommand(core::EntityId tableId, int pos, int count)
    : tableId_(tableId)
    // The header row stays on top: a row asked for above it goes right below.
    , pos_(std::max(pos, core::Table::kHeaderRow + 1))
    , count_(count)
{
}

std::string InsertRowsCommand::label() const
{
    return "插入 " + std::to_string(count_) + " 行";
}

bool InsertRowsCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || count_ <= 0 || pos_ < 0 || pos_ > table->rowCount()) {
        error = "无法插入行";
        return false;
    }
    if (inserted_.empty()) {
        // First run: the model allocates the fresh ids; the command keeps them
        // so that a later run reproduces the same rows.
        inserted_ = ctx.model.insertRows(tableId_, pos_, count_);
    } else {
        // Redo: bring the same rows back under their former ids.
        insertRowsWithIds(ctx, tableId_, pos_, inserted_);
    }
    return true;
}

void InsertRowsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || inserted_.empty()) {
        return;
    }
    int pos = table->rowCount();
    for (const core::EntityId id : inserted_) {
        const int rowPos = table->rowPos(id);
        if (rowPos >= 0) {
            pos = std::min(pos, rowPos);
        }
    }
    if (pos < table->rowCount()) {
        ctx.model.removeRows(tableId_, pos, static_cast<int>(inserted_.size()));
    }
}

// ---- InsertColumnsCommand -------------------------------------------------------------------

InsertColumnsCommand::InsertColumnsCommand(core::EntityId tableId, int pos, int count)
    : tableId_(tableId)
    , pos_(pos)
    , count_(count)
{
}

std::string InsertColumnsCommand::label() const
{
    return "插入 " + std::to_string(count_) + " 列";
}

bool InsertColumnsCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || count_ <= 0 || pos_ < 0 || pos_ > table->colCount()) {
        error = "无法插入列";
        return false;
    }
    if (inserted_.empty()) {
        inserted_ = ctx.model.insertColumns(tableId_, pos_, count_);
    } else {
        insertColumnsWithIds(ctx, tableId_, pos_, inserted_);
    }
    return true;
}

void InsertColumnsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || inserted_.empty()) {
        return;
    }
    int pos = table->colCount();
    for (const core::EntityId id : inserted_) {
        const int colPos = table->colPos(id);
        if (colPos >= 0) {
            pos = std::min(pos, colPos);
        }
    }
    if (pos < table->colCount()) {
        ctx.model.removeColumns(tableId_, pos, static_cast<int>(inserted_.size()));
    }
}

// ---- RemoveRowsCommand ----------------------------------------------------------------------

RemoveRowsCommand::RemoveRowsCommand(core::EntityId tableId, int pos, int count)
    : tableId_(tableId)
    , pos_(pos)
    , count_(count)
{
}

std::string RemoveRowsCommand::label() const
{
    return "删除 " + std::to_string(count_) + " 行";
}

bool RemoveRowsCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法删除行";
        return false;
    }
    // Redo finds the rows again by id; the first run uses the position.
    int pos = pos_;
    int count = count_;
    if (!removed_.empty()) {
        const int currentPos = table->rowPos(removed_.front().row.id);
        if (currentPos >= 0) {
            pos = currentPos;
        }
        count = static_cast<int>(removed_.size());
    }
    if (count_ <= 0 || pos < core::Table::kHeaderRow + 1 || pos + count > table->rowCount()) {
        // pos 0 is the header row, which is never removed.
        error = "无法删除行（标题行不能删除）";
        return false;
    }

    removed_.clear();
    for (int i = 0; i < count; ++i) {
        removed_.push_back(RemovedRow{table->rows[static_cast<std::size_t>(pos + i)]});
    }
    merged_ = capturedRangesTouching(*table, true, pos, count);
    ctx.model.removeRows(tableId_, pos, count);
    return true;
}

void RemoveRowsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || removed_.empty()) {
        return;
    }
    std::vector<core::EntityId> ids;
    ids.reserve(removed_.size());
    for (const RemovedRow& entry : removed_) {
        ids.push_back(entry.row.id);
    }
    insertRowsWithIds(ctx, tableId_, pos_, ids);
    // The records come back with id, order key, height, flags, style, cells.
    for (std::size_t i = 0; i < removed_.size(); ++i) {
        const int pos = table->rowPos(removed_[i].row.id);
        if (pos >= 0) {
            table->rows[static_cast<std::size_t>(pos)] = removed_[i].row;
        }
    }
    // insertRow chose provisional order keys; renumber from the restored
    // visual order so the keys and the id index agree again.
    table->renumberRows();
    table->syncBounds();
    ctx.model.noteRows(tableId_, table->rowIds());
    // The rows are back where they were: their neighbours read them again.
    ctx.model.noteRowsInserted(tableId_, ids);

    std::vector<core::CellKey> cellKeys;
    for (const RemovedRow& entry : removed_) {
        for (const auto& [colId, cell] : entry.row.cells) {
            (void)cell;
            cellKeys.push_back(core::CellKey{tableId_, entry.row.id, colId});
        }
    }
    ctx.model.noteCells(tableId_, cellKeys);
    restoreMergedRanges(ctx, tableId_, merged_);
}

// ---- RemoveColumnsCommand -------------------------------------------------------------------

RemoveColumnsCommand::RemoveColumnsCommand(core::EntityId tableId, int pos, int count)
    : tableId_(tableId)
    , pos_(pos)
    , count_(count)
{
}

std::string RemoveColumnsCommand::label() const
{
    return "删除 " + std::to_string(count_) + " 列";
}

bool RemoveColumnsCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法删除列";
        return false;
    }
    int pos = pos_;
    int count = count_;
    if (!removed_.empty()) {
        const int currentPos = table->colPos(removed_.front().id);
        if (currentPos >= 0) {
            pos = currentPos;
        }
        count = static_cast<int>(removed_.size());
    }
    if (count_ <= 0 || pos < 0 || pos + count > table->colCount()) {
        error = "无法删除列";
        return false;
    }

    removed_.assign(table->cols.begin() + pos, table->cols.begin() + pos + count);
    cells_.clear();
    for (auto& row : table->rows) {
        for (int i = 0; i < count; ++i) {
            const core::EntityId colId = table->cols[static_cast<std::size_t>(pos + i)].id;
            const auto it = row.cells.find(colId);
            if (it != row.cells.end()) {
                cells_.emplace_back(core::CellKey{tableId_, row.id, colId}, it->second);
            }
        }
    }
    merged_ = capturedRangesTouching(*table, false, pos, count);
    ctx.model.removeColumns(tableId_, pos, count);
    return true;
}

void RemoveColumnsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || removed_.empty()) {
        return;
    }
    std::vector<core::EntityId> ids;
    ids.reserve(removed_.size());
    for (const core::Table::Column& column : removed_) {
        ids.push_back(column.id);
    }
    insertColumnsWithIds(ctx, tableId_, pos_, ids);
    for (std::size_t i = 0; i < removed_.size(); ++i) {
        const int pos = table->colPos(removed_[i].id);
        if (pos >= 0) {
            table->cols[static_cast<std::size_t>(pos)] = removed_[i];
        }
    }
    table->renumberColumns();
    table->syncBounds();
    noteColumns(ctx.model, tableId_, table->colIds());

    std::vector<core::CellKey> cellKeys;
    for (const auto& [key, cell] : cells_) {
        const int pos = table->rowPos(key.rowId);
        if (pos < 0) {
            continue;
        }
        table->rows[static_cast<std::size_t>(pos)].cells[key.colId] = cell;
        cellKeys.push_back(key);
    }
    ctx.model.noteCells(tableId_, cellKeys);
    // A column that came back with its formula is subscribed again.
    ctx.formulaEngine.syncTable(*table);
    ctx.model.noteCells(tableId_, cellKeys);
    restoreMergedRanges(ctx, tableId_, merged_);
}

// ---- MoveRowsCommand ------------------------------------------------------------------------

MoveRowsCommand::MoveRowsCommand(core::EntityId tableId, int fromPos, int count, int toPos)
    : tableId_(tableId)
    , fromPos_(fromPos)
    , count_(count)
    , toPos_(toPos)
{
}

std::string MoveRowsCommand::label() const
{
    return "移动行";
}

bool MoveRowsCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || count_ <= 0 || fromPos_ < 0 || fromPos_ + count_ > table->rowCount() || toPos_ < 0
        || toPos_ > table->rowCount()) {
        error = "无法移动行";
        return false;
    }
    moved_.clear();
    for (int i = 0; i < count_; ++i) {
        moved_.push_back(table->rowIdAt(fromPos_ + i));
    }
    ctx.model.moveRows(tableId_, fromPos_, count_, toPos_);
    return true;
}

void MoveRowsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || moved_.empty()) {
        return;
    }
    const int from = table->rowPos(moved_.front());
    if (from < 0) {
        return;
    }
    // The block starts at its toPos now; moveRows inserts it so that it starts
    // at fromPos_ again (the insertion index counts before the removal).
    const int to = fromPos_ > from ? fromPos_ + count_ : fromPos_;
    ctx.model.moveRows(tableId_, from, count_, to);
}

// ---- MoveColumnsCommand ---------------------------------------------------------------------

MoveColumnsCommand::MoveColumnsCommand(core::EntityId tableId, int fromPos, int count, int toPos)
    : tableId_(tableId)
    , fromPos_(fromPos)
    , count_(count)
    , toPos_(toPos)
{
}

std::string MoveColumnsCommand::label() const
{
    return "移动列";
}

bool MoveColumnsCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || count_ <= 0 || fromPos_ < 0 || fromPos_ + count_ > table->colCount() || toPos_ < 0
        || toPos_ > table->colCount()) {
        error = "无法移动列";
        return false;
    }
    moved_.clear();
    for (int i = 0; i < count_; ++i) {
        moved_.push_back(table->colIdAt(fromPos_ + i));
    }
    ctx.model.moveColumns(tableId_, fromPos_, count_, toPos_);
    return true;
}

void MoveColumnsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || moved_.empty()) {
        return;
    }
    const int from = table->colPos(moved_.front());
    if (from < 0) {
        return;
    }
    const int to = fromPos_ > from ? fromPos_ + count_ : fromPos_;
    ctx.model.moveColumns(tableId_, from, count_, to);
}

// ---- ResizeRowsCommand ----------------------------------------------------------------------

ResizeRowsCommand::ResizeRowsCommand(core::EntityId tableId, std::vector<std::pair<int, double>> heightByPos)
    : tableId_(tableId)
    , heightByPos_(std::move(heightByPos))
{
}

std::string ResizeRowsCommand::label() const
{
    return "调整行高";
}

std::uint64_t ResizeRowsCommand::mergeId() const
{
    return hashId(kSaltResizeRows, tableId_);
}

bool ResizeRowsCommand::tryMerge(const ICommand& next)
{
    const auto* other = dynamic_cast<const ResizeRowsCommand*>(&next);
    if (other == nullptr || other->tableId_ != tableId_) {
        return false;
    }
    // The newest heights win; heights_ keeps the values before the first run.
    for (std::size_t i = 0; i < other->heights_.size(); ++i) {
        const core::EntityId rowId = std::get<0>(other->heights_[i]);
        const double after = std::get<2>(other->heights_[i]);
        const auto existing = std::find_if(heights_.begin(), heights_.end(),
            [rowId](const auto& entry) { return std::get<0>(entry) == rowId; });
        if (existing != heights_.end()) {
            std::get<2>(*existing) = after;
        } else {
            heights_.push_back(other->heights_[i]);
        }
    }
    for (const auto& [pos, height] : other->heightByPos_) {
        const auto existing = std::find_if(heightByPos_.begin(), heightByPos_.end(),
            [pos](const auto& entry) { return entry.first == pos; });
        if (existing != heightByPos_.end()) {
            existing->second = height;
        } else {
            heightByPos_.emplace_back(pos, height);
        }
    }
    return true;
}

bool ResizeRowsCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法调整行高";
        return false;
    }
    for (const auto& [pos, height] : heightByPos_) {
        (void)height;
        if (pos < 0 || pos >= table->rowCount()) {
            error = "无法调整行高";
            return false;
        }
    }

    heights_.clear();
    for (const auto& [pos, height] : heightByPos_) {
        const core::EntityId rowId = table->rowIdAt(pos);
        const double before = table->rows[static_cast<std::size_t>(pos)].height;
        if (std::any_of(heights_.begin(), heights_.end(),
                [rowId](const auto& entry) { return std::get<0>(entry) == rowId; })) {
            continue;
        }
        ctx.model.setRowHeight(tableId_, pos, height);
        heights_.emplace_back(rowId, before, table->rows[static_cast<std::size_t>(pos)].height);
    }
    return true;
}

void ResizeRowsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        return;
    }
    std::vector<core::EntityId> changed;
    for (const auto& [rowId, before, after] : heights_) {
        (void)after;
        const int pos = table->rowPos(rowId);
        if (pos < 0) {
            continue;
        }
        // Direct assignment: the captured height is restored exactly, even
        // when the model's clamp would alter it.
        table->rows[static_cast<std::size_t>(pos)].height = before;
        changed.push_back(rowId);
    }
    if (!changed.empty()) {
        table->syncBounds();
        ctx.model.noteRows(tableId_, changed);
    }
}

// ---- ResizeColumnsCommand -------------------------------------------------------------------

ResizeColumnsCommand::ResizeColumnsCommand(core::EntityId tableId, std::vector<std::pair<int, double>> widthByPos)
    : tableId_(tableId)
    , widthByPos_(std::move(widthByPos))
{
}

std::string ResizeColumnsCommand::label() const
{
    return "调整列宽";
}

std::uint64_t ResizeColumnsCommand::mergeId() const
{
    return hashId(kSaltResizeColumns, tableId_);
}

bool ResizeColumnsCommand::tryMerge(const ICommand& next)
{
    const auto* other = dynamic_cast<const ResizeColumnsCommand*>(&next);
    if (other == nullptr || other->tableId_ != tableId_) {
        return false;
    }
    for (std::size_t i = 0; i < other->widths_.size(); ++i) {
        const core::EntityId colId = std::get<0>(other->widths_[i]);
        const double after = std::get<2>(other->widths_[i]);
        const auto existing = std::find_if(widths_.begin(), widths_.end(),
            [colId](const auto& entry) { return std::get<0>(entry) == colId; });
        if (existing != widths_.end()) {
            std::get<2>(*existing) = after;
        } else {
            widths_.push_back(other->widths_[i]);
        }
    }
    for (const auto& [pos, width] : other->widthByPos_) {
        const auto existing = std::find_if(widthByPos_.begin(), widthByPos_.end(),
            [pos](const auto& entry) { return entry.first == pos; });
        if (existing != widthByPos_.end()) {
            existing->second = width;
        } else {
            widthByPos_.emplace_back(pos, width);
        }
    }
    return true;
}

bool ResizeColumnsCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法调整列宽";
        return false;
    }
    for (const auto& [pos, width] : widthByPos_) {
        (void)width;
        if (pos < 0 || pos >= table->colCount()) {
            error = "无法调整列宽";
            return false;
        }
    }

    widths_.clear();
    for (const auto& [pos, width] : widthByPos_) {
        const core::EntityId colId = table->colIdAt(pos);
        const double before = table->cols[static_cast<std::size_t>(pos)].width;
        if (std::any_of(widths_.begin(), widths_.end(),
                [colId](const auto& entry) { return std::get<0>(entry) == colId; })) {
            continue;
        }
        ctx.model.setColumnWidth(tableId_, pos, width);
        widths_.emplace_back(colId, before, table->cols[static_cast<std::size_t>(pos)].width);
    }
    return true;
}

void ResizeColumnsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        return;
    }
    std::vector<core::EntityId> changed;
    for (const auto& [colId, before, after] : widths_) {
        (void)after;
        const int pos = table->colPos(colId);
        if (pos < 0) {
            continue;
        }
        table->cols[static_cast<std::size_t>(pos)].width = before;
        changed.push_back(colId);
    }
    if (!changed.empty()) {
        table->syncBounds();
        noteColumns(ctx.model, tableId_, changed);
    }
}

// ---- SetRowsHiddenCommand -------------------------------------------------------------------

SetRowsHiddenCommand::SetRowsHiddenCommand(core::EntityId tableId, std::vector<int> positions, bool hidden)
    : tableId_(tableId)
    , positions_(std::move(positions))
    , hidden_(hidden)
{
}

std::string SetRowsHiddenCommand::label() const
{
    return hidden_ ? "隐藏行" : "显示行";
}

bool SetRowsHiddenCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法更改行的隐藏状态";
        return false;
    }
    for (const int pos : positions_) {
        if (pos < 0 || pos >= table->rowCount()) {
            error = "无法更改行的隐藏状态";
            return false;
        }
    }

    previous_.clear();
    for (const int pos : positions_) {
        // The header row is always shown, whatever a selection that covers it asks for.
        if (hidden_ && pos == core::Table::kHeaderRow) {
            continue;
        }
        const core::EntityId rowId = table->rowIdAt(pos);
        if (std::any_of(previous_.begin(), previous_.end(),
                [rowId](const auto& entry) { return entry.first == rowId; })) {
            continue;
        }
        previous_.emplace_back(rowId, table->rows[static_cast<std::size_t>(pos)].hidden);
    }
    if (!positions_.empty() && previous_.empty()) {
        error = "标题行不能隐藏";
        return false;
    }
    for (const int pos : positions_) {
        ctx.model.setRowHidden(tableId_, pos, hidden_);
    }
    return true;
}

void SetRowsHiddenCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        return;
    }
    for (const auto& [rowId, hidden] : previous_) {
        const int pos = table->rowPos(rowId);
        if (pos >= 0) {
            table->rows[static_cast<std::size_t>(pos)].hidden = hidden;
        }
    }
    table->syncBounds();
    std::vector<core::EntityId> ids;
    for (const auto& [rowId, hidden] : previous_) {
        (void)hidden;
        ids.push_back(rowId);
    }
    ctx.model.noteRows(tableId_, ids);
}

// ---- SetColumnsHiddenCommand ----------------------------------------------------------------

SetColumnsHiddenCommand::SetColumnsHiddenCommand(core::EntityId tableId, std::vector<int> positions, bool hidden)
    : tableId_(tableId)
    , positions_(std::move(positions))
    , hidden_(hidden)
{
}

std::string SetColumnsHiddenCommand::label() const
{
    return hidden_ ? "隐藏列" : "显示列";
}

bool SetColumnsHiddenCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法更改列的隐藏状态";
        return false;
    }
    for (const int pos : positions_) {
        if (pos < 0 || pos >= table->colCount()) {
            error = "无法更改列的隐藏状态";
            return false;
        }
    }

    previous_.clear();
    for (const int pos : positions_) {
        const core::EntityId colId = table->colIdAt(pos);
        if (std::any_of(previous_.begin(), previous_.end(),
                [colId](const auto& entry) { return entry.first == colId; })) {
            continue;
        }
        previous_.emplace_back(colId, table->cols[static_cast<std::size_t>(pos)].hidden);
    }
    for (const int pos : positions_) {
        ctx.model.setColumnHidden(tableId_, pos, hidden_);
    }
    return true;
}

void SetColumnsHiddenCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        return;
    }
    for (const auto& [colId, hidden] : previous_) {
        const int pos = table->colPos(colId);
        if (pos >= 0) {
            table->cols[static_cast<std::size_t>(pos)].hidden = hidden;
        }
    }
    table->syncBounds();
    std::vector<core::EntityId> ids;
    for (const auto& [colId, hidden] : previous_) {
        (void)hidden;
        ids.push_back(colId);
    }
    noteColumns(ctx.model, tableId_, ids);
}

// ---- SetRowsFilteredOutCommand --------------------------------------------------------------

SetRowsFilteredOutCommand::SetRowsFilteredOutCommand(core::EntityId tableId, std::vector<int> positions, bool filteredOut)
    : tableId_(tableId)
    , positions_(std::move(positions))
    , filteredOut_(filteredOut)
{
}

std::string SetRowsFilteredOutCommand::label() const
{
    return filteredOut_ ? "筛选行" : "取消筛选";
}

bool SetRowsFilteredOutCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法更改行的筛选状态";
        return false;
    }
    for (const int pos : positions_) {
        if (pos < 0 || pos >= table->rowCount()) {
            error = "无法更改行的筛选状态";
            return false;
        }
    }

    previous_.clear();
    for (const int pos : positions_) {
        const core::EntityId rowId = table->rowIdAt(pos);
        if (std::any_of(previous_.begin(), previous_.end(),
                [rowId](const auto& entry) { return entry.first == rowId; })) {
            continue;
        }
        previous_.emplace_back(rowId, table->rows[static_cast<std::size_t>(pos)].filteredOut);
    }
    for (const int pos : positions_) {
        ctx.model.setRowFilteredOut(tableId_, pos, filteredOut_);
    }
    return true;
}

void SetRowsFilteredOutCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        return;
    }
    for (const auto& [rowId, filteredOut] : previous_) {
        const int pos = table->rowPos(rowId);
        if (pos >= 0) {
            table->rows[static_cast<std::size_t>(pos)].filteredOut = filteredOut;
        }
    }
    std::vector<core::EntityId> ids;
    for (const auto& [rowId, filteredOut] : previous_) {
        (void)filteredOut;
        ids.push_back(rowId);
    }
    ctx.model.noteRows(tableId_, ids);
}

// ---- ReorderRowsCommand ---------------------------------------------------------------------

ReorderRowsCommand::ReorderRowsCommand(core::EntityId tableId, std::vector<core::EntityId> rowIdsInOrder)
    : tableId_(tableId)
    , order_(std::move(rowIdsInOrder))
{
}

std::string ReorderRowsCommand::label() const
{
    return "排序行";
}

bool ReorderRowsCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr || order_.size() != static_cast<std::size_t>(table->rowCount())) {
        error = "无法按该顺序排列行";
        return false;
    }
    for (const core::EntityId id : order_) {
        if (table->rowPos(id) < 0) {
            error = "无法按该顺序排列行";
            return false;
        }
    }
    for (std::size_t i = 0; i < order_.size(); ++i) {
        for (std::size_t j = i + 1; j < order_.size(); ++j) {
            if (order_[i] == order_[j]) {
                error = "无法按该顺序排列行";
                return false;
            }
        }
    }

    // The header row is the first row, whatever the order says.
    if (!order_.empty() && order_.front() != table->rowIdAt(core::Table::kHeaderRow)) {
        error = "无法按该顺序排列行（标题行固定在最前）";
        return false;
    }

    previous_ = table->rowIds();
    ctx.model.reorderRows(tableId_, order_);
    return true;
}

void ReorderRowsCommand::undo(CommandContext& ctx)
{
    if (previous_.empty()) {
        return;
    }
    ctx.model.reorderRows(tableId_, previous_);
}

// ---- SetTableOptionsCommand -----------------------------------------------------------------

SetTableOptionsCommand::SetTableOptionsCommand(core::EntityId tableId, core::Table::Options options)
    : tableId_(tableId)
    , options_(options)
{
}

std::string SetTableOptionsCommand::label() const
{
    return "更改表格选项";
}

bool SetTableOptionsCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法更改表格选项";
        return false;
    }
    previous_ = table->options;
    ctx.model.setTableOptions(tableId_, options_);
    return true;
}

void SetTableOptionsCommand::undo(CommandContext& ctx)
{
    ctx.model.setTableOptions(tableId_, previous_);
}

// ---- SetTableRulesCommand -------------------------------------------------------------------

SetTableRulesCommand::SetTableRulesCommand(core::EntityId tableId, Rules rules, std::string json)
    : tableId_(tableId)
    , rules_(rules)
    , json_(std::move(json))
{
}

std::string SetTableRulesCommand::label() const
{
    switch (rules_) {
    case Rules::Sort:
        return "更改排序规则";
    case Rules::Filter:
        return "更改筛选规则";
    case Rules::Conditional:
        return "更改条件高亮规则";
    }
    return "更改表格规则";
}

bool SetTableRulesCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法更改表格规则";
        return false;
    }
    switch (rules_) {
    case Rules::Sort:
        previous_ = table->sortRulesJson;
        ctx.model.setSortRules(tableId_, json_);
        return true;
    case Rules::Filter:
        previous_ = table->filterRulesJson;
        ctx.model.setFilterRules(tableId_, json_);
        return true;
    case Rules::Conditional:
        previous_ = table->conditionalRulesJson;
        ctx.model.setConditionalRules(tableId_, json_);
        return true;
    }
    error = "无法更改表格规则";
    return false;
}

void SetTableRulesCommand::undo(CommandContext& ctx)
{
    switch (rules_) {
    case Rules::Sort:
        ctx.model.setSortRules(tableId_, previous_);
        return;
    case Rules::Filter:
        ctx.model.setFilterRules(tableId_, previous_);
        return;
    case Rules::Conditional:
        ctx.model.setConditionalRules(tableId_, previous_);
        return;
    }
}

} // namespace ousia::app
