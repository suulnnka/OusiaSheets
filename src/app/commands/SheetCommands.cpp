#include "app/commands/Commands.h"

#include "core/model/CanvasObject.h"
#include "core/model/Document.h"
#include "core/model/Sheet.h"
#include "core/model/Table.h"
#include "formula/FormulaEngine.h"

#include <algorithm>
#include <memory>

namespace ousia::app {
namespace {

constexpr std::int64_t kSheetOrderKeyStep = 65536;

// Adds a copy of *blueprint* (which the command keeps) and enforces the
// z-order the blueprint carries: addObject always assigns max + 1.
core::CanvasObject& addCopyWithZOrder(CommandContext& ctx, const core::CanvasObject& blueprint)
{
    core::CanvasObject& added = ctx.model.addObject(blueprint.clone());
    if (added.zIndex() != blueprint.zIndex()) {
        added.setZIndex(blueprint.zIndex());
        ctx.model.noteObject(added.id());
    }
    return added;
}

// Sheets are kept in ascending order-key order; renumber them from the
// current vector order (renumberSheetOrderKeys is private to the model).
void renumberSheetOrderKeys(CommandContext& ctx)
{
    const std::vector<core::Sheet>& sheets = ctx.model.sheets();
    for (std::size_t i = 0; i < sheets.size(); ++i) {
        const core::EntityId id = sheets[i].id;
        const std::int64_t key = static_cast<std::int64_t>(i) * kSheetOrderKeyStep;
        if (core::Sheet* sheet = ctx.model.sheetById(id); sheet != nullptr && sheet->orderKey != key) {
            sheet->orderKey = key;
        }
    }
    ctx.model.note(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::SheetsReordered));
}

// Registers / unregisters the formula cells of every table on a sheet.
void setSheetFormulasRegistered(CommandContext& ctx, const core::Sheet& sheet, bool registered)
{
    for (const auto& object : sheet.objects) {
        const auto* table = dynamic_cast<const core::Table*>(object.get());
        if (table == nullptr) {
            continue;
        }
        for (const auto& row : table->rows) {
            for (const auto& [colId, cell] : row.cells) {
                (void)colId;
                const core::CellKey key{table->id(), row.id, colId};
                if (cell.isFormula() && registered) {
                    ctx.formulaEngine.registerCell(key);
                } else if (cell.isFormula()) {
                    ctx.formulaEngine.unregisterCell(key);
                }
            }
        }
    }
}

int sheetIndex(const core::DocumentModel& model, core::EntityId sheetId)
{
    const std::vector<core::Sheet>& sheets = model.sheets();
    for (std::size_t i = 0; i < sheets.size(); ++i) {
        if (sheets[i].id == sheetId) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// The new sheet of a duplication, right after the sheet *sourceId* and
// looking like it. The source is named by id on purpose: adding a sheet may
// move the model's sheet vector, which would leave a reference to it dangling.
void placeSheetCopy(CommandContext& ctx, core::EntityId copyId, const std::string& name, core::EntityId sourceId,
    const std::string& bgColor, bool showGrid)
{
    // adoptSheet is the loader path: it allocates nothing, so the sheet comes
    // up under the id the command chose.
    ctx.model.adoptSheet(copyId, name);
    ctx.model.note(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::SheetAdded, core::kInvalidId, copyId));
    ctx.model.setSheetAppearance(copyId, bgColor, showGrid);
    ctx.model.moveSheet(copyId, sheetIndex(ctx.model, sourceId) + 1);
}

} // namespace

// ---- AddSheetCommand ------------------------------------------------------------------------

AddSheetCommand::AddSheetCommand(std::string name)
    : name_(std::move(name))
{
}

std::string AddSheetCommand::label() const
{
    return "新建工作表";
}

bool AddSheetCommand::execute(CommandContext& ctx, std::string& error)
{
    if (sheetId_ != core::kInvalidId) {
        if (ctx.model.sheetById(sheetId_) != nullptr) {
            error = "工作表已存在";
            return false;
        }
        // Redo: the sheet comes back under its former id, appended last like
        // addSheet would. adoptSheet is the loader path: it allocates nothing.
        ctx.model.adoptSheet(sheetId_, name_);
        renumberSheetOrderKeys(ctx);
        ctx.model.note(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::SheetAdded, core::kInvalidId, sheetId_));
        return true;
    }
    core::Sheet& sheet = ctx.model.addSheet(name_);
    sheetId_ = sheet.id;
    name_ = sheet.name; // the model resolves an empty or taken name
    return true;
}

void AddSheetCommand::undo(CommandContext& ctx)
{
    ctx.model.removeSheet(sheetId_);
}

// ---- RemoveSheetCommand ---------------------------------------------------------------------

RemoveSheetCommand::RemoveSheetCommand(core::EntityId sheetId)
    : sheetId_(sheetId)
{
}

std::string RemoveSheetCommand::label() const
{
    return "删除工作表";
}

bool RemoveSheetCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Sheet* sheet = ctx.model.sheetById(sheetId_);
    if (sheet == nullptr) {
        error = "无法删除不存在的工作表";
        return false;
    }
    if (ctx.model.sheets().size() <= 1) {
        error = "无法删除最后一个工作表";
        return false;
    }

    name_ = sheet->name;
    index_ = sheetIndex(ctx.model, sheetId_);
    bgColor_ = sheet->bgColor;
    showGrid_ = sheet->showGrid;
    objects_.clear();
    for (const auto& object : sheet->objects) {
        objects_.push_back(object->clone());
    }
    setSheetFormulasRegistered(ctx, *sheet, false);
    ctx.model.removeSheet(sheetId_);
    return true;
}

void RemoveSheetCommand::undo(CommandContext& ctx)
{
    if (ctx.model.sheetById(sheetId_) != nullptr) {
        return;
    }
    // The public model API has no way to re-create a sheet under its former
    // id; adoptSheet (the loader path) does, so use it here and report the
    // addition the way addSheet would have.
    ctx.model.adoptSheet(sheetId_, name_);
    ctx.model.note(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::SheetAdded, core::kInvalidId, sheetId_));
    ctx.model.setSheetAppearance(sheetId_, bgColor_, showGrid_);
    // Back to its old place among the sheets (also renumbers the order keys).
    const int count = static_cast<int>(ctx.model.sheets().size());
    if (index_ >= 0 && index_ < count) {
        ctx.model.moveSheet(sheetId_, index_);
    } else {
        renumberSheetOrderKeys(ctx);
    }
    for (const auto& blueprint : objects_) {
        addCopyWithZOrder(ctx, *blueprint);
    }
    if (const core::Sheet* sheet = ctx.model.sheetById(sheetId_); sheet != nullptr) {
        setSheetFormulasRegistered(ctx, *sheet, true);
    }
}

// ---- DuplicateSheetCommand ------------------------------------------------------------------

DuplicateSheetCommand::DuplicateSheetCommand(core::EntityId sheetId)
    : sheetId_(sheetId)
{
}

std::string DuplicateSheetCommand::label() const
{
    return "复制工作表";
}

bool DuplicateSheetCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Sheet* source = ctx.model.sheetById(sheetId_);
    if (source == nullptr) {
        error = "无法复制不存在的工作表";
        return false;
    }
    const std::string sourceName = source->name;
    const std::string bgColor = source->bgColor;
    const bool showGrid = source->showGrid;
    if (copyId_ == core::kInvalidId) {
        // First run: the sheet, then a copy of everything on it. The copies
        // are made against the empty sheet and kept, so that undo and redo
        // show the same objects under the same ids.
        copyId_ = ctx.model.allocId();
        name_ = ctx.model.uniqueSheetName(sourceName + " 副本");
        placeSheetCopy(ctx, copyId_, name_, sheetId_, bgColor, showGrid);
        CopyIds ids(ctx.model);
        source = ctx.model.sheetById(sheetId_);
        // A chart may read a table that is copied after it: bind every object first.
        for (const auto& object : source->objects) {
            (void)ids.copyOf(object->id());
        }
        for (const auto& object : source->objects) {
            ObjectCopy copy = copyObject(ctx.model, *object, copyId_, ids);
            objects_.push_back(std::move(copy.object));
            formulas_.push_back(std::move(copy.formulas));
        }
    } else {
        placeSheetCopy(ctx, copyId_, name_, sheetId_, bgColor, showGrid);
    }
    for (std::size_t i = 0; i < objects_.size(); ++i) {
        addCopyWithZOrder(ctx, *objects_[i]);
        storeFormulas(ctx, formulas_[i]);
    }
    return true;
}

void DuplicateSheetCommand::undo(CommandContext& ctx)
{
    const core::Sheet* sheet = ctx.model.sheetById(copyId_);
    if (sheet == nullptr) {
        return;
    }
    setSheetFormulasRegistered(ctx, *sheet, false);
    ctx.model.removeSheet(copyId_);
}

// ---- RenameSheetCommand ---------------------------------------------------------------------

RenameSheetCommand::RenameSheetCommand(core::EntityId sheetId, std::string name)
    : sheetId_(sheetId)
    , name_(std::move(name))
{
}

std::string RenameSheetCommand::label() const
{
    return "重命名工作表";
}

bool RenameSheetCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Sheet* sheet = ctx.model.sheetById(sheetId_);
    if (sheet == nullptr || !core::DocumentModel::isValidObjectName(name_)
        || (ctx.model.sheetByName(name_) != nullptr && ctx.model.sheetByName(name_)->id != sheetId_)) {
        error = "无法重命名工作表";
        return false;
    }
    previous_ = sheet->name;
    ctx.model.renameSheet(sheetId_, name_);
    return true;
}

void RenameSheetCommand::undo(CommandContext& ctx)
{
    core::Sheet* sheet = ctx.model.sheetById(sheetId_);
    if (sheet == nullptr) {
        return;
    }
    sheet->name = previous_;
    ctx.model.note(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::SheetChanged, core::kInvalidId, sheetId_));
}

// ---- MoveSheetCommand -----------------------------------------------------------------------

MoveSheetCommand::MoveSheetCommand(core::EntityId sheetId, int newIndex)
    : sheetId_(sheetId)
    , newIndex_(newIndex)
{
}

std::string MoveSheetCommand::label() const
{
    return "移动工作表";
}

bool MoveSheetCommand::execute(CommandContext& ctx, std::string& error)
{
    const int index = sheetIndex(ctx.model, sheetId_);
    const int count = static_cast<int>(ctx.model.sheets().size());
    if (index < 0 || newIndex_ < 0 || newIndex_ >= count) {
        error = "无法移动工作表";
        return false;
    }
    previous_ = index;
    ctx.model.moveSheet(sheetId_, newIndex_);
    return true;
}

void MoveSheetCommand::undo(CommandContext& ctx)
{
    ctx.model.moveSheet(sheetId_, previous_);
}

// ---- SetSheetAppearanceCommand --------------------------------------------------------------

SetSheetAppearanceCommand::SetSheetAppearanceCommand(core::EntityId sheetId, std::string bgColor, bool showGrid)
    : sheetId_(sheetId)
    , bgColor_(std::move(bgColor))
    , showGrid_(showGrid)
{
}

std::string SetSheetAppearanceCommand::label() const
{
    return "更改工作表外观";
}

bool SetSheetAppearanceCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::Sheet* sheet = ctx.model.sheetById(sheetId_);
    if (sheet == nullptr) {
        error = "无法更改工作表外观";
        return false;
    }
    previousColor_ = sheet->bgColor;
    previousGrid_ = sheet->showGrid;
    ctx.model.setSheetAppearance(sheetId_, bgColor_, showGrid_);
    return true;
}

void SetSheetAppearanceCommand::undo(CommandContext& ctx)
{
    ctx.model.setSheetAppearance(sheetId_, previousColor_, previousGrid_);
}

} // namespace ousia::app
