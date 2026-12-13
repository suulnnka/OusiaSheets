#pragma once

#include "core/model/Cell.h"
#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"

#include <string>
#include <string_view>

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// What text typed into a cell means (PRD sections 4.3 and 5): a literal, or
// a formula when it starts with "=".
struct CellInput {
    enum class Kind { Value, Formula };

    Kind kind = Kind::Value;
    // The literal for Kind::Value; empty text gives an empty cell.
    core::CellValue value;
    // The formula's source without the leading "=" for Kind::Formula.
    std::string formula;
    // The text ended with "%": the cell should take the percent format.
    bool percentInput = false;
    // The text was recognised as a date or a time.
    bool dateTimeInput = false;
};

CellInput interpretCellInput(std::string_view text, const core::CellFormat& currentFormat);

// Stores *text* in *cell* the way typing it there would, through the
// session's commands: a formula that does not compile is kept and shows
// #SYNTAX!, as the cell editor leaves it. Returns false when the session
// refused. An empty *text* empties the cell; the undo stack is left alone
// when the text would change nothing.
bool commitCellInput(app::DocumentSession& session, const core::CellKey& cell, std::string_view text);

// The display text of a cell for the cell editor to start with: the formula
// source with "=" in front, else the raw value as it can be typed back
// ("1234.5", the text, "true"); empty for a blank cell.
std::string editableText(const core::DocumentModel& document, const core::Cell& cell);

} // namespace ousia::ui
