#pragma once

#include "app/Command.h"
#include "core/model/Document.h"
#include "formula/transpiler/FormulaIr.h"

#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ousia::app {

// Ids handed out while objects are copied. What was bound here is followed by
// the references of the copies: once the id of table A is bound, a copied
// formula or chart that read A reads the copy of A. Everything else keeps
// pointing where it did.
class CopyIds {
public:
    explicit CopyIds(core::DocumentModel& model)
        : model_(model)
    {
    }

    core::EntityId fresh() { return model_.allocId(); }
    // The id *from* was bound to; a new one otherwise, which *from* is then
    // bound to.
    core::EntityId copyOf(core::EntityId from)
    {
        if (const auto it = map_.find(from); it != map_.end()) {
            return it->second;
        }
        const core::EntityId id = model_.allocId();
        map_[from] = id;
        return id;
    }
    void bind(core::EntityId from, core::EntityId to) { map_[from] = to; }
    // The id *id* was bound to, or *id* itself.
    core::EntityId mapped(core::EntityId id) const
    {
        const auto it = map_.find(id);
        return it == map_.end() ? id : it->second;
    }

private:
    core::DocumentModel& model_;
    std::unordered_map<core::EntityId, core::EntityId> map_;
};

// A formula of a copied table. *ir* carries the copy's ids and is rendered
// once the table is on its sheet; a source that never compiled has none and
// is stored as it reads.
struct CopiedFormula {
    core::CellKey key; // by the copy's ids
    std::string source;
    std::optional<formula::FormulaIr> ir;
};

// A canvas object for another place in the document, with an identity of its
// own: object, rows, columns and merged ranges are new, and so are the
// formulas — a pasted or duplicated table never shares an id with its origin.
struct ObjectCopy {
    std::unique_ptr<core::CanvasObject> object;
    std::vector<CopiedFormula> formulas;
};

// Deep copy of *source* for the sheet *sheetId*, which has to exist: the copy
// keeps its bounds, rotation and place in the z-order and takes the first
// free name after its own (on a duplicated sheet that is the same name). The
// formulas, sort/filter/conditional rules and the chart source follow the ids
// bound in *ids*, and the ids given out here are bound in turn — so bind the
// objects of a batch (ids.copyOf) before copying the first of them when they
// refer to each other.
ObjectCopy copyObject(const core::DocumentModel& model, const core::CanvasObject& source, core::EntityId sheetId,
    CopyIds& ids);

// Stores the formulas of *formulas* in the tables they name, which have to
// be on their sheets by now: the sources are rendered against the document,
// so they show the copies' names.
void storeFormulas(CommandContext& ctx, const std::vector<CopiedFormula>& formulas);

} // namespace ousia::app
