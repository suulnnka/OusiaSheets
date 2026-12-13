#pragma once

#include "core/model/Table.h"
#include "core/types/EntityId.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace ousia::core {

// Position rectangle of a merged block.
struct MergedBlock {
    int row = -1;
    int col = -1;
    int rowSpan = 1;
    int colSpan = 1;
    EntityId rangeId = kInvalidId;
};

// O(1) lookup of merged blocks by cell position. Built from a Table's merged
// ranges; rebuild it whenever the ranges or the table structure change.
class MergedRangeIndex {
public:
    void rebuild(const Table& table);

    int rowCount() const { return rowCount_; }
    int colCount() const { return colCount_; }
    bool empty() const { return anchors_.empty(); }

    // Block whose top-left corner is (row, col), or nullptr.
    const MergedBlock* anchorAt(int row, int col) const;
    // Block covering (row, col), whichever part of it the position is.
    const MergedBlock* blockAt(int row, int col) const;
    bool isMerged(int row, int col) const { return blockAt(row, col) != nullptr; }
    // Every block, in row-major order of its top-left corner.
    const std::vector<MergedBlock>& blocks() const { return blocks_; }

private:
    static std::uint64_t key(int row, int col) { return (static_cast<std::uint64_t>(row) << 32) | static_cast<std::uint32_t>(col); }

    int rowCount_ = 0;
    int colCount_ = 0;
    std::vector<MergedBlock> blocks_;
    std::unordered_map<std::uint64_t, std::uint32_t> anchors_;   // top-left -> block index
    std::unordered_map<std::uint64_t, std::uint32_t> coverage_;  // any covered cell -> block index
};

} // namespace ousia::core
