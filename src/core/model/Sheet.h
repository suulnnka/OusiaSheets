#pragma once

#include "core/model/CanvasObject.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ousia::core {

// One canvas page (sheets). `objects` is kept in ascending z-index order.
class Sheet {
public:
    Sheet() = default;
    Sheet(const Sheet&) = delete;
    Sheet& operator=(const Sheet&) = delete;
    Sheet(Sheet&&) = default;
    Sheet& operator=(Sheet&&) = default;

    EntityId id = kInvalidId;
    std::string name;
    std::int64_t orderKey = 0;
    std::string bgColor = "#F5F5F7";
    bool showGrid = false;
    double zoom = 1.0;
    double scrollX = 0.0;
    double scrollY = 0.0;
    std::int64_t createdAt = 0;
    std::int64_t updatedAt = 0;

    std::vector<std::unique_ptr<CanvasObject>> objects;

    CanvasObject* objectById(EntityId id) const;
    template <class T>
    T* objectById(EntityId id) const
    {
        return dynamic_cast<T*>(objectById(id));
    }

    bool isNameTaken(std::string_view name, EntityId exceptId = kInvalidId) const;
};

} // namespace ousia::core
