#pragma once

#include <cstdint>

namespace ousia::core {

// Stable 64-bit primary key shared by every document entity kind (sheets,
// canvas objects, rows, columns, ...). Ids are never reused within a document
// and 0 marks "no id".
using EntityId = std::uint64_t;

inline constexpr EntityId kInvalidId = 0;

} // namespace ousia::core
