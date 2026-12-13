#include "core/layout/MergedRangeIndex.h"

namespace ousia::core {

void MergedRangeIndex::rebuild(const Table& table)
{
    rowCount_ = table.rowCount();
    colCount_ = table.colCount();
    blocks_.clear();
    anchors_.clear();
    coverage_.clear();

    // Stale ids (rows or columns deleted meanwhile) simply drop out.
    blocks_.reserve(table.mergedRanges.size());
    for (const auto& range : table.mergedRanges) {
        const int r1 = table.rowPos(range.startRowId);
        const int r2 = table.rowPos(range.endRowId);
        const int c1 = table.colPos(range.startColId);
        const int c2 = table.colPos(range.endColId);
        if (r1 < 0 || r2 < r1 || c1 < 0 || c2 < c1) {
            continue;
        }
        MergedBlock block;
        block.row = r1;
        block.col = c1;
        block.rowSpan = r2 - r1 + 1;
        block.colSpan = c2 - c1 + 1;
        block.rangeId = range.id;
        const auto index = static_cast<std::uint32_t>(blocks_.size());
        blocks_.push_back(block);
        anchors_[key(r1, c1)] = index;
        for (int r = r1; r <= r2; ++r) {
            for (int c = c1; c <= c2; ++c) {
                coverage_[key(r, c)] = index;
            }
        }
    }
}

const MergedBlock* MergedRangeIndex::anchorAt(int row, int col) const
{
    const auto it = anchors_.find(key(row, col));
    return it == anchors_.end() ? nullptr : &blocks_[it->second];
}

const MergedBlock* MergedRangeIndex::blockAt(int row, int col) const
{
    const auto it = coverage_.find(key(row, col));
    return it == coverage_.end() ? nullptr : &blocks_[it->second];
}

} // namespace ousia::core
