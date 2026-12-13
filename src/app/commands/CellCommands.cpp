#include "app/commands/Commands.h"

#include "core/model/Document.h"
#include "core/model/Table.h"
#include "core/util/ColumnLabel.h"
#include "core/util/Text.h"
#include "formula/FormulaEngine.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace ousia::app {
namespace {

// ---- small shared helpers -------------------------------------------------------------------

constexpr std::uint64_t kSaltEditCells = 0x51ED1CE110ull;
constexpr std::uint64_t kSaltSetFormulas = 0x51F0AD2A05ull;
constexpr std::uint64_t kSaltSetCellStyles = 0x51CE11005ull;

// 64-bit id mixer for merge ids; a hash of the target is enough here.
std::uint64_t mixInto(std::uint64_t hash, std::uint64_t value)
{
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
    return hash * 0xC2B2AE3D27D4EB4Full;
}

std::uint64_t hashIds(std::uint64_t salt, std::uint64_t a, std::uint64_t b, std::uint64_t c)
{
    std::uint64_t hash = mixInto(mixInto(mixInto(salt, a), b), c);
    return hash != 0 ? hash : salt;
}

// The header fixes the command members, so label() cannot reach the model to
// turn cell ids into "B3". execute() therefore remembers the position-derived
// label for *this* here; label() falls back to a position-free wording.
std::unordered_map<const ICommand*, std::string>& labelStore()
{
    static std::unordered_map<const ICommand*, std::string> store;
    return store;
}

std::string rememberedLabel(const ICommand* command)
{
    const auto it = labelStore().find(command);
    return it != labelStore().end() ? it->second : std::string();
}

void rememberLabel(const ICommand* command, std::string label)
{
    auto& store = labelStore();
    if (store.size() > 4096) {
        store.clear(); // commands of long sessions would otherwise accumulate
    }
    store[command] = std::move(label);
}

// "B3" of a cell key, or empty when the table no longer holds the ids.
std::string cellPositionLabel(core::DocumentModel& model, const core::CellKey& key)
{
    const core::Table* table = model.tableById(key.tableId);
    if (table == nullptr) {
        return {};
    }
    const int rowPos = table->rowPos(key.rowId);
    const int colPos = table->colPos(key.colId);
    if (rowPos < 0 || colPos < 0) {
        return {};
    }
    return std::string(core::columnLabel(colPos)) + std::to_string(rowPos + 1);
}

// "= A2 * 2" -> "A2 * 2": surrounding whitespace and one leading '='.
std::string stripFormulaSource(std::string_view raw)
{
    std::string source = core::trimCopy(raw);
    if (!source.empty() && source.front() == '=') {
        source.erase(source.begin());
        source = core::trimCopy(source);
    }
    return source;
}

// Groups the keys per table so that one batched event per table is emitted.
void noteCellChanges(core::DocumentModel& model, const std::vector<core::CellKey>& keys)
{
    std::vector<core::EntityId> tables;
    for (const core::CellKey& key : keys) {
        if (std::find(tables.begin(), tables.end(), key.tableId) == tables.end()) {
            tables.push_back(key.tableId);
        }
    }
    for (const core::EntityId tableId : tables) {
        std::vector<core::CellKey> grouped;
        for (const core::CellKey& key : keys) {
            if (key.tableId == tableId) {
                grouped.push_back(key);
            }
        }
        model.noteCells(tableId, grouped);
    }
}

// The cell as it was, or nullopt when the store did not hold it yet.
std::optional<core::Cell> capturedCell(core::Table& table, const core::CellKey& key)
{
    const core::Cell* existing = table.cell(key.rowId, key.colId);
    if (existing == nullptr) {
        return std::nullopt;
    }
    return *existing;
}

// Writes a captured cell back and keeps the formula engine in step.
void restoreCell(CommandContext& ctx, core::Table& table, const core::CellKey& key,
    const std::optional<core::Cell>& previous)
{
    if (previous.has_value()) {
        table.cellOrCreate(key.rowId, key.colId) = *previous;
        table.pruneCell(key.rowId, key.colId);
        if (table.cell(key.rowId, key.colId) != nullptr && previous->isFormula()) {
            ctx.formulaEngine.registerCell(key);
        } else {
            ctx.formulaEngine.unregisterCell(key);
        }
    } else {
        table.eraseCell(key.rowId, key.colId);
        ctx.formulaEngine.unregisterCell(key);
    }
}

// True when the key was captured already (duplicate keys in one command).
bool alreadyCaptured(const std::vector<std::pair<core::CellKey, std::optional<core::Cell>>>& previous,
    const core::CellKey& key)
{
    return std::any_of(previous.begin(), previous.end(), [&key](const auto& entry) { return entry.first == key; });
}

} // namespace

// ---- EditCellsCommand -----------------------------------------------------------------------

EditCellsCommand::EditCellsCommand(std::vector<std::pair<core::CellKey, core::CellValue>> cells)
    : cells_(std::move(cells))
{
}

std::string EditCellsCommand::label() const
{
    if (cells_.size() == 1) {
        const std::string remembered = rememberedLabel(this);
        return !remembered.empty() ? remembered : std::string("编辑单元格");
    }
    return "编辑 " + std::to_string(cells_.size()) + " 个单元格";
}

std::uint64_t EditCellsCommand::mergeId() const
{
    if (cells_.size() != 1) {
        return 0;
    }
    return hashIds(kSaltEditCells, cells_[0].first.tableId, cells_[0].first.rowId, cells_[0].first.colId);
}

bool EditCellsCommand::tryMerge(const ICommand& next)
{
    const auto* other = dynamic_cast<const EditCellsCommand*>(&next);
    if (other == nullptr || cells_.size() != 1 || other->cells_.size() != 1
        || other->cells_[0].first != cells_[0].first) {
        return false;
    }
    // The newest value wins; previous_ keeps the state before the first run.
    cells_[0].second = other->cells_[0].second;
    return true;
}

bool EditCellsCommand::execute(CommandContext& ctx, std::string& error)
{
    for (const auto& [key, value] : cells_) {
        (void)value;
        const core::Table* table = ctx.model.tableById(key.tableId);
        if (table == nullptr || table->rowPos(key.rowId) < 0 || table->colPos(key.colId) < 0) {
            error = "无法编辑不存在的单元格";
            return false;
        }
    }
    if (cells_.size() == 1) {
        const std::string position = cellPositionLabel(ctx.model, cells_[0].first);
        if (!position.empty()) {
            rememberLabel(this, "编辑单元格 " + position);
        }
    }

    previous_.clear();
    std::vector<core::CellKey> keys;
    keys.reserve(cells_.size());
    for (const auto& [key, value] : cells_) {
        core::Table* table = ctx.model.tableById(key.tableId);
        if (!alreadyCaptured(previous_, key)) {
            previous_.emplace_back(key, capturedCell(*table, key));
        }
        core::Cell& cell = table->cellOrCreate(key.rowId, key.colId);
        cell.value = value;
        cell.cached = core::CellValue{};
        cell.formula.clear();
        cell.formulaIr.clear();
        if (cell.isBlank()) {
            table->pruneCell(key.rowId, key.colId);
        }
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) {
            keys.push_back(key);
        }
    }
    for (const core::CellKey& key : keys) {
        ctx.formulaEngine.unregisterCell(key);
    }
    noteCellChanges(ctx.model, keys);
    return true;
}

void EditCellsCommand::undo(CommandContext& ctx)
{
    std::vector<core::CellKey> keys;
    for (const auto& [key, previous] : previous_) {
        core::Table* table = ctx.model.tableById(key.tableId);
        if (table == nullptr) {
            continue;
        }
        restoreCell(ctx, *table, key, previous);
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) {
            keys.push_back(key);
        }
    }
    noteCellChanges(ctx.model, keys);
}

// ---- SetFormulasCommand ---------------------------------------------------------------------

SetFormulasCommand::SetFormulasCommand(std::vector<std::pair<core::CellKey, std::string>> sources, bool allowInvalid)
    : sources_(std::move(sources))
    , allowInvalid_(allowInvalid)
{
}

std::string SetFormulasCommand::label() const
{
    if (sources_.size() == 1) {
        const std::string remembered = rememberedLabel(this);
        return !remembered.empty() ? remembered : std::string("输入公式");
    }
    return "输入公式";
}

std::uint64_t SetFormulasCommand::mergeId() const
{
    if (sources_.size() != 1) {
        return 0;
    }
    return hashIds(kSaltSetFormulas, sources_[0].first.tableId, sources_[0].first.rowId, sources_[0].first.colId);
}

bool SetFormulasCommand::tryMerge(const ICommand& next)
{
    const auto* other = dynamic_cast<const SetFormulasCommand*>(&next);
    if (other == nullptr || sources_.size() != 1 || other->sources_.size() != 1
        || other->sources_[0].first != sources_[0].first) {
        return false;
    }
    sources_[0].second = other->sources_[0].second;
    return true;
}

bool SetFormulasCommand::execute(CommandContext& ctx, std::string& error)
{
    struct Plan {
        core::CellKey key;
        std::string source;
    };
    std::vector<Plan> plans;
    plans.reserve(sources_.size());
    for (const auto& [key, raw] : sources_) {
        const core::Table* table = ctx.model.tableById(key.tableId);
        if (table == nullptr || table->rowPos(key.rowId) < 0 || table->colPos(key.colId) < 0) {
            error = "无法在不存在的单元格中输入公式";
            return false;
        }
        plans.push_back(Plan{key, stripFormulaSource(raw)});
    }
    if (!allowInvalid_) {
        // Validate every source before touching any cell.
        for (const Plan& plan : plans) {
            if (plan.source.empty()) {
                continue;
            }
            const core::Table* table = ctx.model.tableById(plan.key.tableId);
            const formula::Location where{plan.key.tableId, table->rowPos(plan.key.rowId), table->colPos(plan.key.colId)};
            const formula::CompileResult compiled = ctx.formulaEngine.compile(where, plan.source);
            if (!compiled.ok) {
                error = !compiled.error.empty() ? compiled.error : std::string("公式无法编译");
                return false;
            }
        }
    }
    if (plans.size() == 1) {
        const std::string position = cellPositionLabel(ctx.model, plans[0].key);
        if (!position.empty()) {
            rememberLabel(this, "输入公式 " + position);
        }
    }

    previous_.clear();
    std::vector<core::CellKey> keys;
    keys.reserve(plans.size());
    for (const Plan& plan : plans) {
        core::Table* table = ctx.model.tableById(plan.key.tableId);
        if (!alreadyCaptured(previous_, plan.key)) {
            previous_.emplace_back(plan.key, capturedCell(*table, plan.key));
        }
        if (plan.source.empty()) {
            // An empty source turns the cell into an empty literal cell.
            core::Cell& cell = table->cellOrCreate(plan.key.rowId, plan.key.colId);
            cell.value = core::CellValue{};
            cell.cached = core::CellValue{};
            cell.formula.clear();
            cell.formulaIr.clear();
            if (cell.isBlank()) {
                table->pruneCell(plan.key.rowId, plan.key.colId);
            }
            ctx.formulaEngine.unregisterCell(plan.key);
        } else {
            // With allowInvalid_ the engine keeps a source that does not
            // compile: the cell shows #SYNTAX! and can be repaired in place.
            std::string engineError;
            (void)ctx.formulaEngine.setFormula(plan.key, plan.source, &engineError);
        }
        if (std::find(keys.begin(), keys.end(), plan.key) == keys.end()) {
            keys.push_back(plan.key);
        }
    }
    noteCellChanges(ctx.model, keys);
    return true;
}

void SetFormulasCommand::undo(CommandContext& ctx)
{
    std::vector<core::CellKey> keys;
    for (const auto& [key, previous] : previous_) {
        core::Table* table = ctx.model.tableById(key.tableId);
        if (table == nullptr) {
            continue;
        }
        restoreCell(ctx, *table, key, previous);
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) {
            keys.push_back(key);
        }
    }
    noteCellChanges(ctx.model, keys);
}

// ---- SetCellStylesCommand -------------------------------------------------------------------

SetCellStylesCommand::SetCellStylesCommand(std::vector<core::CellKey> cells, std::int32_t styleId, std::int32_t formatId)
    : cells_(std::move(cells))
    , styleId_(styleId)
    , formatId_(formatId)
{
}

std::string SetCellStylesCommand::label() const
{
    return "设置单元格样式";
}

std::uint64_t SetCellStylesCommand::mergeId() const
{
    if (cells_.size() != 1) {
        return 0;
    }
    return hashIds(kSaltSetCellStyles, cells_[0].tableId, cells_[0].rowId, cells_[0].colId);
}

bool SetCellStylesCommand::tryMerge(const ICommand& next)
{
    const auto* other = dynamic_cast<const SetCellStylesCommand*>(&next);
    if (other == nullptr || cells_.size() != 1 || other->cells_.size() != 1 || other->cells_[0] != cells_[0]) {
        return false;
    }
    // The newest values win; previous_ keeps the state before the first run.
    styleId_ = other->styleId_;
    formatId_ = other->formatId_;
    return true;
}

bool SetCellStylesCommand::execute(CommandContext& ctx, std::string& error)
{
    for (const core::CellKey& key : cells_) {
        const core::Table* table = ctx.model.tableById(key.tableId);
        if (table == nullptr || table->rowPos(key.rowId) < 0 || table->colPos(key.colId) < 0) {
            error = "无法设置单元格样式";
            return false;
        }
    }

    previous_.clear();
    for (const core::CellKey& key : cells_) {
        const bool captured = std::any_of(previous_.begin(), previous_.end(),
            [&key](const auto& entry) { return entry.first == key; });
        if (captured) {
            continue;
        }
        const core::Table* table = ctx.model.tableById(key.tableId);
        const core::Cell* existing = table->cell(key.rowId, key.colId);
        const std::int32_t styleId = existing != nullptr ? existing->styleId : 0;
        const std::int32_t formatId = existing != nullptr ? existing->formatId : 0;
        previous_.emplace_back(key, std::make_pair(styleId, formatId));
    }
    for (const core::CellKey& key : cells_) {
        core::Table* table = ctx.model.tableById(key.tableId);
        core::Cell& cell = table->cellOrCreate(key.rowId, key.colId);
        if (styleId_ >= 0) {
            cell.styleId = styleId_;
        }
        if (formatId_ >= 0) {
            cell.formatId = formatId_;
        }
        if (cell.isBlank()) {
            table->pruneCell(key.rowId, key.colId);
        }
    }
    noteCellChanges(ctx.model, cells_);
    return true;
}

void SetCellStylesCommand::undo(CommandContext& ctx)
{
    for (const auto& [key, styleAndFormat] : previous_) {
        core::Table* table = ctx.model.tableById(key.tableId);
        if (table == nullptr) {
            continue;
        }
        core::Cell& cell = table->cellOrCreate(key.rowId, key.colId);
        cell.styleId = styleAndFormat.first;
        cell.formatId = styleAndFormat.second;
        if (cell.isBlank()) {
            table->pruneCell(key.rowId, key.colId);
        }
    }
    noteCellChanges(ctx.model, cells_);
}

// ---- MergeCellsCommand ----------------------------------------------------------------------

MergeCellsCommand::MergeCellsCommand(core::EntityId tableId, int startRow, int startCol, int endRow, int endCol)
    : tableId_(tableId)
    , startRow_(startRow)
    , startCol_(startCol)
    , endRow_(endRow)
    , endCol_(endCol)
{
}

std::string MergeCellsCommand::label() const
{
    return "合并单元格";
}

bool MergeCellsCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法合并这些单元格";
        return false;
    }
    // The rectangle the model will normalise the request to.
    const int startRow = std::clamp(std::min(startRow_, endRow_), 0, table->rowCount() - 1);
    const int endRow = std::clamp(std::max(startRow_, endRow_), 0, table->rowCount() - 1);
    const int startCol = std::clamp(std::min(startCol_, endCol_), 0, table->colCount() - 1);
    const int endCol = std::clamp(std::max(startCol_, endCol_), 0, table->colCount() - 1);

    // Capture the ranges the merge replaces, before anything changes.
    replaced_.clear();
    for (const core::MergedRange& range : table->mergedRanges) {
        const int r1 = table->rowPos(range.startRowId);
        const int r2 = table->rowPos(range.endRowId);
        const int c1 = table->colPos(range.startColId);
        const int c2 = table->colPos(range.endColId);
        if (r1 < 0 || r2 < r1 || c1 < 0 || c2 < c1) {
            continue;
        }
        const bool touches = r1 <= endRow && r2 >= startRow && c1 <= endCol && c2 >= startCol;
        if (touches) {
            replaced_.push_back(range);
        }
    }

    if (!ctx.model.mergeCells(tableId_, startRow_, startCol_, endRow_, endCol_)) {
        replaced_.clear();
        error = "无法合并这些单元格";
        return false;
    }
    mergedId_ = core::kInvalidId;
    if (const core::MergedRange* made = table->mergedRangeAt(startRow, startCol); made != nullptr) {
        mergedId_ = made->id;
    }
    return true;
}

void MergeCellsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        return;
    }
    if (mergedId_ != core::kInvalidId) {
        std::erase_if(table->mergedRanges, [this](const core::MergedRange& range) { return range.id == mergedId_; });
    }
    // The ranges the merge replaced come back verbatim, ids included.
    for (const core::MergedRange& range : replaced_) {
        const bool present = std::any_of(table->mergedRanges.begin(), table->mergedRanges.end(),
            [&range](const core::MergedRange& existing) { return existing.id == range.id; });
        if (!present) {
            table->mergedRanges.push_back(range);
        }
    }
    ctx.model.note(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::MergedRangesChanged, tableId_));
}

// ---- UnmergeCellsCommand --------------------------------------------------------------------

UnmergeCellsCommand::UnmergeCellsCommand(core::EntityId tableId, std::vector<core::EntityId> mergedRangeIds)
    : tableId_(tableId)
{
    // The ids travel as placeholders until execute() resolves the full ranges.
    ranges_.reserve(mergedRangeIds.size());
    for (const core::EntityId id : mergedRangeIds) {
        core::MergedRange placeholder;
        placeholder.id = id;
        ranges_.push_back(placeholder);
    }
}

std::string UnmergeCellsCommand::label() const
{
    return "取消合并";
}

bool UnmergeCellsCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        error = "无法取消合并这些单元格";
        return false;
    }
    // Resolve every id first: the model is touched only when all exist.
    std::vector<core::MergedRange> found;
    found.reserve(ranges_.size());
    for (const core::MergedRange& wanted : ranges_) {
        const auto it = std::find_if(table->mergedRanges.begin(), table->mergedRanges.end(),
            [&wanted](const core::MergedRange& range) { return range.id == wanted.id; });
        if (it == table->mergedRanges.end()) {
            error = "找不到要取消合并的单元格";
            return false;
        }
        found.push_back(*it);
    }
    ranges_ = std::move(found);
    for (const core::MergedRange& range : ranges_) {
        std::erase_if(table->mergedRanges,
            [&range](const core::MergedRange& existing) { return existing.id == range.id; });
    }
    first_ = false;
    ctx.model.note(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::MergedRangesChanged, tableId_));
    return true;
}

void UnmergeCellsCommand::undo(CommandContext& ctx)
{
    core::Table* table = ctx.model.tableById(tableId_);
    if (table == nullptr) {
        return;
    }
    // The split ranges come back verbatim, ids included.
    for (const core::MergedRange& range : ranges_) {
        const bool present = std::any_of(table->mergedRanges.begin(), table->mergedRanges.end(),
            [&range](const core::MergedRange& existing) { return existing.id == range.id; });
        if (!present) {
            table->mergedRanges.push_back(range);
        }
    }
    ctx.model.note(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::MergedRangesChanged, tableId_));
}

} // namespace ousia::app
