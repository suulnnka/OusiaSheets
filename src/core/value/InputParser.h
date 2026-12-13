#pragma once

#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"

#include <optional>
#include <string_view>

namespace ousia::core {

struct ParsedInput {
    CellValue value;
    // The text ended with "%": the caller may switch the cell to percent format.
    bool percentInput = false;
    // The text was recognised as a date and/or time.
    bool dateTimeInput = false;
};

// Interprets text typed into a cell that currently carries *format* (PRD
// section 5). Input that does not fit the format falls back to the automatic
// rules, and finally to plain text, so that no user input is ever rejected.
ParsedInput parseCellInput(std::string_view text, const CellFormat& format);

// Text starting with '=' is a formula. Returns its source without the '='.
std::optional<std::string> formulaSourceOf(std::string_view text);

// ISO-like civil date with an optional time: "2026-01-05", "2026/1/5 9:30",
// "2026.01.05T09:30:15". Returns milliseconds since the epoch in the machine's
// local timezone.
std::optional<double> parseDateTimeInput(std::string_view text);

// "2h 30m", "1d 4h", "90m", "1:30", "45s", "2.5h", "1天2小时" in milliseconds.
std::optional<double> parseDurationInput(std::string_view text);

} // namespace ousia::core
