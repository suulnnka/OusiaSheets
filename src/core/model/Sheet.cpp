#include "core/model/Sheet.h"

#include <algorithm>

namespace ousia::core {

CanvasObject* Sheet::objectById(EntityId id) const
{
    const auto it = std::find_if(objects.begin(), objects.end(), [id](const auto& object) { return object->id() == id; });
    return it == objects.end() ? nullptr : it->get();
}

bool Sheet::isNameTaken(std::string_view name, EntityId exceptId) const
{
    return std::any_of(objects.begin(), objects.end(), [name, exceptId](const auto& object) {
        return object->id() != exceptId && object->name() == name;
    });
}

} // namespace ousia::core
