#pragma once

#include "core/model/Document.h"
#include "core/util/Status.h"
#include "core/value/ValueFormatter.h"

#include <string>
#include <string_view>

namespace ousia::io {

// Creates a table named *name* (made unique) on the sheet from a JSON
// document: either an array of objects (the keys become the header row, in
// first-seen order) or an array of arrays (the first row is the header).
// Nested values are stored as JSON text. *outTable receives the new table.
core::Status importJson(core::DocumentModel& model, core::EntityId sheetId, std::string_view text,
    const std::string& name, core::Table*& outTable);

// Array of objects, one per body row, keyed by the header texts.
std::string exportJson(const core::Grid& grid, bool formatted,
    const core::FormatContext& context = core::FormatContext{});

// Same, but *formatted* display text also resolves the cell formats of the
// grid against *formats* (an unknown or zero format id renders automatically).
std::string exportJson(const core::Grid& grid, bool formatted,
    const core::FormatPool* formats, const core::FormatContext& context = core::FormatContext{});

} // namespace ousia::io
