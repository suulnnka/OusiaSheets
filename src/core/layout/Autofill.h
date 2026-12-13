#pragma once

#include "core/types/CellValue.h"

#include <vector>

namespace ousia::core {

// Series inference for the yellow autofill handle (PRD 4.3) and for
// copy-down operations.
//
// Given the literal values of the seed cells, in fill direction, produces the
// next *count* values:
//   * numbers and durations continue an arithmetic progression (a single seed
//     is copied);
//   * dates advance by the observed step (days, or whole months when the seeds
//     sit on the same day of month);
//   * text with an embedded number increments it and keeps zero padding
//     ("Item3", "第007号", "1月");
//   * well-known lists cycle: months, weekdays and quarters in English and
//     Chinese;
//   * anything else repeats the seed pattern cyclically.
//
// Formula cells are not handled here; they are shifted by the app layer.
std::vector<CellValue> extrapolateValues(const std::vector<CellValue>& seed, std::size_t count);

} // namespace ousia::core
