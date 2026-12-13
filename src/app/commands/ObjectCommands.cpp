#include "app/commands/Commands.h"

#include "core/model/CanvasObject.h"
#include "core/model/Document.h"
#include "core/model/Sheet.h"
#include "core/model/Table.h"

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ousia::app {
namespace {

constexpr std::uint64_t kSaltSetObjectBounds = 0x50B0AD5ull;
constexpr std::uint64_t kSaltRotateObject = 0x50A7E11ull;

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

// Rebuilds a sheet's object vector in the given bottom-to-top order and
// renumbers the z indexes. The model has no reorder API of its own; the
// direct edit is reported per object, like bringToFront does.
void applyObjectOrder(CommandContext& ctx, core::Sheet& sheet, const std::vector<core::EntityId>& bottomToTop)
{
    std::vector<std::unique_ptr<core::CanvasObject>> detached = std::move(sheet.objects);
    sheet.objects.clear();
    sheet.objects.reserve(detached.size());
    for (const core::EntityId id : bottomToTop) {
        const auto it = std::find_if(detached.begin(), detached.end(),
            [id](const auto& object) { return object != nullptr && object->id() == id; });
        if (it == detached.end()) {
            continue; // validated before; cannot happen
        }
        auto object = std::move(*it);
        *it = nullptr;
        object->setZIndex(static_cast<int>(sheet.objects.size()));
        sheet.objects.push_back(std::move(object));
    }
    for (const auto& object : sheet.objects) {
        ctx.model.noteObject(object->id());
    }
}

} // namespace

// ---- makeTable ------------------------------------------------------------------------------

std::unique_ptr<core::Table> makeTable(const core::DocumentModel& model, core::EntityId sheetId, std::string name,
    double x, double y, int rowCount, int colCount)
{
    auto table = std::make_unique<core::Table>(core::kInvalidId, sheetId, std::move(name));
    table->setBounds(core::Rect{x, y, 0.0, 0.0});
    rowCount = std::clamp(rowCount, 1, 1000000);
    colCount = std::clamp(colCount, 1, 16384);
    // DocumentModel::allocId() is non-const, but the ids must come from the
    // document so that they can never clash with existing ones.
    auto& ids = const_cast<core::DocumentModel&>(model);
    for (int c = 0; c < colCount; ++c) {
        table->appendColumn(ids.allocId(), static_cast<std::int64_t>(c) * core::Table::kOrderKeyStep,
            table->options.defaultColWidth);
    }
    for (int r = 0; r < rowCount; ++r) {
        table->appendRow(ids.allocId(), static_cast<std::int64_t>(r) * core::Table::kOrderKeyStep,
            table->options.defaultRowHeight);
    }
    table->syncBounds();
    return table;
}

// ---- AddObjectCommand -----------------------------------------------------------------------

AddObjectCommand::AddObjectCommand(std::unique_ptr<core::CanvasObject> object, std::vector<CopiedFormula> formulas)
    : object_(std::move(object))
    , formulas_(std::move(formulas))
{
}

std::string AddObjectCommand::label() const
{
    if (object_ == nullptr) {
        return "添加对象";
    }
    // The brief's nouns: objectBaseName fits every type but the text box.
    if (object_->type() == core::ObjectType::TextBox) {
        return "添加文本";
    }
    return "添加" + std::string(core::objectBaseName(object_->type()));
}

bool AddObjectCommand::execute(CommandContext& ctx, std::string& error)
{
    if (object_ == nullptr || ctx.model.sheetById(object_->sheetId()) == nullptr) {
        error = "无法添加对象";
        return false;
    }
    if (object_->id() == core::kInvalidId) {
        // First run: the document allocates the id; the command keeps it so
        // that undo and redo show the same object.
        core::CanvasObject& added = ctx.model.addObject(object_->clone());
        object_->setId(added.id());
        object_->setSheetId(added.sheetId());
        object_->setName(added.name());
        object_->setZIndex(added.zIndex());
    } else {
        // Redo: the id (and name) are remembered; enforce the z-order too.
        addCopyWithZOrder(ctx, *object_);
    }
    storeFormulas(ctx, formulas_);
    return true;
}

void AddObjectCommand::undo(CommandContext& ctx)
{
    if (object_ == nullptr || object_->id() == core::kInvalidId) {
        return;
    }
    // The grid is gone after this; the session's recalculation step drops the
    // formulas that were on it and recomputes whoever read them.
    ctx.model.removeObject(object_->id());
}

// ---- RemoveObjectsCommand -------------------------------------------------------------------

RemoveObjectsCommand::RemoveObjectsCommand(std::vector<core::EntityId> objectIds)
    : ids_(std::move(objectIds))
{
}

std::string RemoveObjectsCommand::label() const
{
    return "移除对象";
}

bool RemoveObjectsCommand::execute(CommandContext& ctx, std::string& error)
{
    for (const core::EntityId id : ids_) {
        if (ctx.model.objectById(id) == nullptr) {
            error = "无法移除不存在的对象";
            return false;
        }
    }

    removed_.clear();
    zIndexes_.clear();
    for (const core::EntityId id : ids_) {
        const core::CanvasObject* object = ctx.model.objectById(id);
        removed_.push_back(object->clone());
        zIndexes_.push_back(object->zIndex());
    }
    for (const core::EntityId id : ids_) {
        ctx.model.removeObject(id);
    }
    return true;
}

void RemoveObjectsCommand::undo(CommandContext& ctx)
{
    if (removed_.empty()) {
        return;
    }
    // Bring them back bottom to top, so the sheet keeps its vector sorted.
    std::vector<std::size_t> order(removed_.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(),
        [this](std::size_t a, std::size_t b) { return zIndexes_[a] < zIndexes_[b]; });
    for (const std::size_t index : order) {
        addCopyWithZOrder(ctx, *removed_[index]);
    }
}

// ---- ReplaceObjectCommand -------------------------------------------------------------------

ReplaceObjectCommand::ReplaceObjectCommand(std::unique_ptr<core::CanvasObject> replacement)
    : replacement_(std::move(replacement))
{
}

std::string ReplaceObjectCommand::label() const
{
    return "替换对象";
}

bool ReplaceObjectCommand::execute(CommandContext& ctx, std::string& error)
{
    const core::CanvasObject* existing = replacement_ != nullptr ? ctx.model.objectById(replacement_->id()) : nullptr;
    if (replacement_ == nullptr || existing == nullptr) {
        error = "无法替换不存在的对象";
        return false;
    }

    previous_ = existing->clone();
    zIndex_ = existing->zIndex();
    ctx.model.removeObject(replacement_->id());
    // Geometry, name and z-order are those of the replacement.
    addCopyWithZOrder(ctx, *replacement_);
    return true;
}

void ReplaceObjectCommand::undo(CommandContext& ctx)
{
    if (replacement_ == nullptr || previous_ == nullptr) {
        return;
    }
    if (ctx.model.objectById(replacement_->id()) != nullptr) {
        ctx.model.removeObject(replacement_->id());
    }
    addCopyWithZOrder(ctx, *previous_);
}

// ---- SetObjectBoundsCommand -----------------------------------------------------------------

SetObjectBoundsCommand::SetObjectBoundsCommand(std::vector<std::pair<core::EntityId, core::Rect>> bounds)
    : bounds_(std::move(bounds))
{
}

std::string SetObjectBoundsCommand::label() const
{
    if (previous_.size() == bounds_.size() && !bounds_.empty()) {
        bool moved = false;
        bool resized = false;
        for (std::size_t i = 0; i < bounds_.size(); ++i) {
            const core::Rect& before = previous_[i].second;
            const core::Rect& after = bounds_[i].second;
            moved = moved || before.x != after.x || before.y != after.y;
            resized = resized || before.width != after.width || before.height != after.height;
        }
        if (!resized) {
            return "移动对象";
        }
        if (!moved) {
            return "调整对象大小";
        }
    }
    return "移动并调整对象";
}

std::uint64_t SetObjectBoundsCommand::mergeId() const
{
    if (bounds_.size() != 1) {
        return 0;
    }
    return hashId(kSaltSetObjectBounds, bounds_[0].first);
}

bool SetObjectBoundsCommand::tryMerge(const ICommand& next)
{
    const auto* other = dynamic_cast<const SetObjectBoundsCommand*>(&next);
    if (other == nullptr || bounds_.size() != 1 || other->bounds_.size() != 1
        || other->bounds_[0].first != bounds_[0].first) {
        return false;
    }
    // The newest bounds win; previous_ keeps the state before the first run.
    bounds_[0].second = other->bounds_[0].second;
    return true;
}

bool SetObjectBoundsCommand::execute(CommandContext& ctx, std::string& error)
{
    for (const auto& [id, rect] : bounds_) {
        (void)rect;
        if (ctx.model.objectById(id) == nullptr) {
            error = "无法更改对象的位置";
            return false;
        }
    }

    previous_.clear();
    for (const auto& [id, rect] : bounds_) {
        previous_.emplace_back(id, ctx.model.objectById(id)->bounds());
    }
    for (const auto& [id, rect] : bounds_) {
        ctx.model.setObjectBounds(id, rect);
    }
    return true;
}

void SetObjectBoundsCommand::undo(CommandContext& ctx)
{
    for (const auto& [id, rect] : previous_) {
        if (ctx.model.objectById(id) != nullptr) {
            ctx.model.setObjectBounds(id, rect);
        }
    }
}

// ---- RotateObjectCommand --------------------------------------------------------------------

RotateObjectCommand::RotateObjectCommand(core::EntityId objectId, double degrees)
    : objectId_(objectId)
    , degrees_(degrees)
{
}

std::string RotateObjectCommand::label() const
{
    return "旋转对象";
}

std::uint64_t RotateObjectCommand::mergeId() const
{
    return hashId(kSaltRotateObject, objectId_);
}

bool RotateObjectCommand::tryMerge(const ICommand& next)
{
    const auto* other = dynamic_cast<const RotateObjectCommand*>(&next);
    if (other == nullptr || other->objectId_ != objectId_) {
        return false;
    }
    degrees_ = other->degrees_;
    return true;
}

bool RotateObjectCommand::execute(CommandContext& ctx, std::string& error)
{
    if (ctx.model.objectById(objectId_) == nullptr) {
        error = "无法旋转对象";
        return false;
    }
    previous_ = ctx.model.objectById(objectId_)->rotation();
    ctx.model.setObjectRotation(objectId_, degrees_);
    return true;
}

void RotateObjectCommand::undo(CommandContext& ctx)
{
    ctx.model.setObjectRotation(objectId_, previous_);
}

// ---- SetObjectOrderCommand ------------------------------------------------------------------

SetObjectOrderCommand::SetObjectOrderCommand(core::EntityId sheetId, std::vector<core::EntityId> bottomToTop)
    : sheetId_(sheetId)
    , order_(std::move(bottomToTop))
{
}

std::string SetObjectOrderCommand::label() const
{
    return "调整叠放顺序";
}

bool SetObjectOrderCommand::execute(CommandContext& ctx, std::string& error)
{
    core::Sheet* sheet = ctx.model.sheetById(sheetId_);
    if (sheet == nullptr || order_.size() != sheet->objects.size()) {
        error = "无法调整叠放顺序";
        return false;
    }
    std::unordered_set<core::EntityId> present;
    for (const auto& object : sheet->objects) {
        present.insert(object->id());
    }
    for (const core::EntityId id : order_) {
        if (!present.erase(id)) {
            error = "无法调整叠放顺序"; // unknown id or listed twice
            return false;
        }
    }

    previous_.clear();
    for (const auto& object : sheet->objects) {
        previous_.emplace_back(object->id(), object->zIndex());
    }
    applyObjectOrder(ctx, *sheet, order_);
    return true;
}

void SetObjectOrderCommand::undo(CommandContext& ctx)
{
    core::Sheet* sheet = ctx.model.sheetById(sheetId_);
    if (sheet == nullptr || previous_.empty()) {
        return;
    }
    // previous_ was captured bottom to top (ascending z index).
    std::vector<core::EntityId> ids;
    ids.reserve(previous_.size());
    for (const auto& [id, zIndex] : previous_) {
        (void)zIndex;
        ids.push_back(id);
    }
    applyObjectOrder(ctx, *sheet, ids);
    // applyObjectOrder renumbers densely; put the captured z indexes back.
    for (const auto& [id, zIndex] : previous_) {
        if (core::CanvasObject* object = sheet->objectById(id); object != nullptr && object->zIndex() != zIndex) {
            object->setZIndex(zIndex);
            ctx.model.noteObject(id);
        }
    }
}

// ---- RenameObjectCommand --------------------------------------------------------------------

RenameObjectCommand::RenameObjectCommand(core::EntityId objectId, std::string name)
    : objectId_(objectId)
    , name_(std::move(name))
{
}

std::string RenameObjectCommand::label() const
{
    return "重命名对象";
}

bool RenameObjectCommand::execute(CommandContext& ctx, std::string& error)
{
    core::CanvasObject* object = ctx.model.objectById(objectId_);
    if (object == nullptr || !core::DocumentModel::isValidObjectName(name_)
        || ctx.model.isObjectNameTaken(object->sheetId(), name_, objectId_)) {
        error = "无法重命名对象";
        return false;
    }
    previous_ = object->name();
    ctx.model.renameObject(objectId_, name_);
    return true;
}

void RenameObjectCommand::undo(CommandContext& ctx)
{
    core::CanvasObject* object = ctx.model.objectById(objectId_);
    if (object == nullptr) {
        return;
    }
    object->setName(previous_);
    ctx.model.noteObject(objectId_);
}

// ---- SetObjectsLockedCommand ----------------------------------------------------------------

SetObjectsLockedCommand::SetObjectsLockedCommand(std::vector<core::EntityId> objectIds, bool locked)
    : ids_(std::move(objectIds))
    , locked_(locked)
{
}

std::string SetObjectsLockedCommand::label() const
{
    return locked_ ? "锁定对象" : "解锁对象";
}

bool SetObjectsLockedCommand::execute(CommandContext& ctx, std::string& error)
{
    for (const core::EntityId id : ids_) {
        if (ctx.model.objectById(id) == nullptr) {
            error = "无法锁定对象";
            return false;
        }
    }

    previous_.clear();
    for (const core::EntityId id : ids_) {
        previous_.emplace_back(id, ctx.model.objectById(id)->isLocked());
    }
    for (const core::EntityId id : ids_) {
        ctx.model.setObjectLocked(id, locked_);
    }
    return true;
}

void SetObjectsLockedCommand::undo(CommandContext& ctx)
{
    for (const auto& [id, locked] : previous_) {
        if (ctx.model.objectById(id) != nullptr) {
            ctx.model.setObjectLocked(id, locked);
        }
    }
}

// ---- SetObjectsVisibleCommand ---------------------------------------------------------------

SetObjectsVisibleCommand::SetObjectsVisibleCommand(std::vector<core::EntityId> objectIds, bool visible)
    : ids_(std::move(objectIds))
    , visible_(visible)
{
}

std::string SetObjectsVisibleCommand::label() const
{
    return visible_ ? "显示对象" : "隐藏对象";
}

bool SetObjectsVisibleCommand::execute(CommandContext& ctx, std::string& error)
{
    for (const core::EntityId id : ids_) {
        if (ctx.model.objectById(id) == nullptr) {
            error = "无法更改对象的可见性";
            return false;
        }
    }

    previous_.clear();
    for (const core::EntityId id : ids_) {
        previous_.emplace_back(id, ctx.model.objectById(id)->isVisible());
    }
    for (const core::EntityId id : ids_) {
        ctx.model.setObjectVisible(id, visible_);
    }
    return true;
}

void SetObjectsVisibleCommand::undo(CommandContext& ctx)
{
    for (const auto& [id, visible] : previous_) {
        if (ctx.model.objectById(id) != nullptr) {
            ctx.model.setObjectVisible(id, visible);
        }
    }
}

} // namespace ousia::app
