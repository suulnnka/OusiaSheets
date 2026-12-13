#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ousia::core {

// "A" .. "Z", "AA" .. "ZZ", ... (0-based index).
std::string columnLabel(int index);
// Inverse of columnLabel; case-insensitive. nullopt for malformed labels.
std::optional<int> columnIndex(std::string_view label);

} // namespace ousia::core
