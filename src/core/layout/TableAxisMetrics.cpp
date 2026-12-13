#include "core/layout/TableAxisMetrics.h"

#include <algorithm>

namespace ousia::core {

void TableAxisMetrics::build(std::vector<AxisEntry> entries)
{
    offsets_.assign(entries.size() + 1, 0.0);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const double extent = entries[i].hidden ? 0.0 : std::max(0.0, entries[i].size);
        offsets_[i + 1] = offsets_[i] + extent;
    }
    entries_ = std::move(entries);
}

void TableAxisMetrics::buildUniform(int count, double size)
{
    std::vector<AxisEntry> entries(static_cast<std::size_t>(std::max(0, count)));
    for (auto& entry : entries) {
        entry.size = size;
    }
    build(std::move(entries));
}

bool TableAxisMetrics::isHidden(int index) const
{
    return index < 0 || index >= count() || entries_[static_cast<std::size_t>(index)].hidden;
}

double TableAxisMetrics::size(int index) const
{
    return index < 0 || index >= count() ? 0.0 : entries_[static_cast<std::size_t>(index)].size;
}

EntityId TableAxisMetrics::id(int index) const
{
    return index < 0 || index >= count() ? kInvalidId : entries_[static_cast<std::size_t>(index)].id;
}

double TableAxisMetrics::start(int index) const
{
    return index < 0 || index > count() ? 0.0 : offsets_[static_cast<std::size_t>(index)];
}

double TableAxisMetrics::end(int index) const
{
    return index < 0 || index >= count() ? 0.0 : offsets_[static_cast<std::size_t>(index + 1)];
}

int TableAxisMetrics::indexAt(double offset) const
{
    if (entries_.empty() || offset < 0.0 || offset >= total()) {
        return -1;
    }
    // upper_bound lands on the first boundary strictly greater than the
    // offset; the entry before it is the one hit. Because hidden entries
    // share boundaries, they can never be that entry.
    const auto it = std::upper_bound(offsets_.begin(), offsets_.end(), offset);
    return static_cast<int>(it - offsets_.begin()) - 1;
}

int TableAxisMetrics::lowerBound(double offset) const
{
    // upper_bound yields the first boundary beyond the offset; the entry
    // owning that boundary is the first one that extends past it.
    const auto it = std::upper_bound(offsets_.begin(), offsets_.end(), offset);
    return std::clamp(static_cast<int>(it - offsets_.begin()) - 1, 0, count());
}

void TableAxisMetrics::rangeFor(double from, double to, int* first, int* last) const
{
    if (first == nullptr || last == nullptr) {
        return;
    }
    if (entries_.empty() || to < 0.0 || from > total()) {
        *first = 1;
        *last = 0; // an empty [first, last] range
        return;
    }
    *first = lowerBound(from);
    // Entries starting before *to* end at the boundary that is the first one
    // at or after it.
    const auto boundary = std::lower_bound(offsets_.begin(), offsets_.end(), to);
    *last = std::min(static_cast<int>(boundary - offsets_.begin()) - 1, count() - 1);
    if (*first > *last) {
        *first = 1;
        *last = 0;
    }
}

int TableAxisMetrics::resizableIndexBefore(int index) const
{
    for (int i = std::min(index, count()) - 1; i >= 0; --i) {
        if (!entries_[static_cast<std::size_t>(i)].hidden) {
            return i;
        }
    }
    return -1;
}

} // namespace ousia::core
