#pragma once

#include "core/json/Json.h"
#include "core/types/CellFormat.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ousia::core {

// Content-addressed pool of immutable records (cell styles, cell formats).
// Ids are small, stable integers starting at 1; 0 always means "not set".
// Because the key is the canonical JSON of the record, two structurally equal
// records always share one id, which is exactly what cell_styles.hash /
// cell_formats.hash persist. Ids may be pre-assigned when loading a document
// so that the in-memory id equals the database row id.
template <typename T, Json (*ToJson)(const T&)>
class ContentPool {
public:
    // Returns the id of an equal existing record, or interns a new one.
    std::int32_t intern(const T& value)
    {
        const std::string key = ToJson(value).dump();
        if (const auto it = byKey_.find(key); it != byKey_.end()) {
            return it->second;
        }
        const auto id = static_cast<std::int32_t>(slots_.size() + 1);
        slots_.push_back(value);
        byKey_.emplace(key, id);
        return id;
    }

    // Registers *value under a caller-chosen id (database row id on load).
    // An existing equal record keeps its first id; the mapping is returned.
    std::int32_t internWithId(std::int32_t id, const T& value)
    {
        if (id <= 0) {
            return intern(value);
        }
        const std::string key = ToJson(value).dump();
        if (const auto it = byKey_.find(key); it != byKey_.end()) {
            return it->second;
        }
        if (static_cast<std::size_t>(id) > slots_.size()) {
            slots_.resize(static_cast<std::size_t>(id));
        }
        slots_[static_cast<std::size_t>(id - 1)] = value;
        byKey_.emplace(std::move(key), id);
        return id;
    }

    const T* find(std::int32_t id) const
    {
        if (id <= 0 || static_cast<std::size_t>(id) > slots_.size()) {
            return nullptr;
        }
        const auto& slot = slots_[static_cast<std::size_t>(id - 1)];
        return slot.has_value() ? &*slot : nullptr;
    }

    // The record for *id*, or *fallback* when the id is unknown (0 = inherit).
    const T& get(std::int32_t id, const T& fallback) const
    {
        const T* found = find(id);
        return found != nullptr ? *found : fallback;
    }

    std::int32_t lookup(const T& value) const
    {
        const auto it = byKey_.find(ToJson(value).dump());
        return it == byKey_.end() ? 0 : it->second;
    }

    // Highest assigned id; iterating 1..maxId() with find() visits every record.
    std::int32_t maxId() const { return static_cast<std::int32_t>(slots_.size()); }

    void clear()
    {
        slots_.clear();
        byKey_.clear();
    }

private:
    std::vector<std::optional<T>> slots_; // index = id - 1
    std::unordered_map<std::string, std::int32_t> byKey_;
};

using StylePool = ContentPool<CellStyle, &cellStyleToJson>;
using FormatPool = ContentPool<CellFormat, &cellFormatToJson>;

} // namespace ousia::core
