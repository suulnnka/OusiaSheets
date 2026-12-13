#include "core/util/ColumnLabel.h"

#include <algorithm>
#include <cstdint>

namespace ousia::core {

std::string columnLabel(int index)
{
    if (index < 0) {
        return {};
    }
    std::string label;
    auto value = static_cast<std::uint64_t>(index) + 1;
    while (value > 0) {
        --value;
        label.push_back(static_cast<char>('A' + value % 26));
        value /= 26;
    }
    std::reverse(label.begin(), label.end());
    return label;
}

std::optional<int> columnIndex(std::string_view label)
{
    // Labels with more than seven letters always overflow int32.
    if (label.empty() || label.size() > 7) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (const char c : label) {
        char lower = c;
        if (c >= 'A' && c <= 'Z') {
            lower = static_cast<char>(c - 'A' + 'a');
        }
        if (lower < 'a' || lower > 'z') {
            return std::nullopt;
        }
        value = value * 26 + static_cast<std::uint64_t>(lower - 'a' + 1);
    }
    if (value > static_cast<std::uint64_t>(INT32_MAX)) {
        return std::nullopt;
    }
    return static_cast<int>(value - 1);
}

} // namespace ousia::core
