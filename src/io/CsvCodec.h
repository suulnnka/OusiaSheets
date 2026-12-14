#pragma once

#include "core/model/Document.h"
#include "core/util/Status.h"
#include "core/value/ValueFormatter.h"

#include <string>
#include <string_view>
#include <vector>

namespace ousia::io {

struct DelimitedFormat {
    // Column separator; 0 auto-detects among comma, semicolon, tab and pipe.
    char separator = 0;
    // The first line becomes the header row (row 0) of the table.
    bool hasHeader = true;
};

struct DelimitedData {
    std::vector<std::vector<std::string>> rows;
    // Separator that was detected or used.
    char separator = ',';
};

// Parses CSV/TSV text (RFC 4180 quoting, doubled quotes, embedded newlines,
// UTF-8 BOM). Rows are padded to the widest row.
core::Status parseDelimited(std::string_view text, const DelimitedFormat& format, DelimitedData& data);

// Quotes only where needed (separator, quote, line break or surrounding blanks).
std::string encodeDelimited(const std::vector<std::vector<std::string>>& rows, char separator);

// Creates a table named *name* (made unique) on the sheet, placed below the
// existing objects, holding the parsed data. Cells are interpreted like typed
// input (numbers, dates, booleans). *outTable receives the new table.
core::Status importDelimited(core::DocumentModel& model, core::EntityId sheetId, std::string_view text,
    const DelimitedFormat& format, const std::string& name, core::Table*& outTable);

// Writes a grid as delimited text. With *formatted* the display text is used,
// otherwise the raw values. Hidden rows and columns are skipped.
std::string exportDelimited(const core::Grid& grid, char separator, bool formatted,
    const core::FormatContext& context = core::FormatContext{});

// Same, but *formatted* display text also resolves the cell formats of the
// grid against *formats* (an unknown or zero format id renders automatically).
std::string exportDelimited(const core::Grid& grid, char separator, bool formatted,
    const core::FormatPool* formats, const core::FormatContext& context = core::FormatContext{});

} // namespace ousia::io
