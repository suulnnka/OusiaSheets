#pragma once

#include "core/types/EntityId.h"

#include <cstdint>
#include <vector>

namespace ousia::core {

class Table;

// One entry of a row/column axis: position, extent and visibility.
struct AxisEntry {
    EntityId id = kInvalidId;
    double size = 0.0;   // height for rows, width for columns
    bool hidden = false;
};

// Prefix-sum index over one axis of a grid (doc 02 section 3.2). Offsets are
// cached so that offset <-> index lookups are binary searches in
// O(log n) regardless of the table size. Hidden entries have zero extent.
class TableAxisMetrics {
public:
    TableAxisMetrics() = default;

    // (Re)builds the index. Entries keep their order; hidden ones collapse.
    void build(std::vector<AxisEntry> entries);
    // Uniform axis (query tables, freshly created tables).
    void buildUniform(int count, double size);

    int count() const { return static_cast<int>(entries_.size()); }
    double total() const { return offsets_.empty() ? 0.0 : offsets_.back(); }
    bool isEmpty() const { return entries_.empty(); }
    bool isHidden(int index) const;
    double size(int index) const;
    EntityId id(int index) const;
    // Start/end offset of an entry (identical when hidden).
    double start(int index) const;
    double end(int index) const;
    // Index whose extent contains *offset*; -1 when the offset is before the
    // first entry, at/after the end, or inside a hidden run.
    int indexAt(double offset) const;
    // First index with end(index) > offset, clamped to [0, count].
    int lowerBound(double offset) const;
    // Range of indices that may intersect [from, to]: [first, last].
    void rangeFor(double from, double to, int* first, int* last) const;
    // Nearest visible index at or before *index* whose boundary can be
    // grabbed for resizing; -1 when there is none.
    int resizableIndexBefore(int index) const;

private:
    std::vector<AxisEntry> entries_;
    std::vector<double> offsets_; // size = entries_.size() + 1
};

} // namespace ousia::core
