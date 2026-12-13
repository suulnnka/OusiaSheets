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

// What text typed into a cell means (PRD sections 4.3 and 5): a literal.
// Text that starts with "=" is no cell's content: the cell editor hands it to
// the column formula editor, because a formula belongs to a column, not to a
// cell (doc 04 section 2.1).
struct CellInput {
    // The literal; empty text gives an empty cell.
    core::CellValue value;
    // The text ended with "%": the cell should take the percent format.
    bool percentInput = false;
    // The text was recognised as a date or a time.
    bool dateTimeInput = false;
};

CellInput interpretCellInput(std::string_view text, const core::CellFormat& currentFormat);

// Stores *text* in *cell* the way typing it there would, through the
// session's commands. Returns false when the session refused — a data row of
// a formula column, whose value the column's formula computes. Text that
// starts with "=" is stored as that text. An empty *text* empties the cell;
// the undo stack is left alone when the text would change nothing.
bool commitCellInput(app::DocumentSession& session, const core::CellKey& cell, std::string_view text);

// The text the cell editor starts with: the value as it can be typed back
// ("1234.5", the text, "true"); empty for a blank cell.
std::string editableText(const core::DocumentModel& document, const core::Cell& cell);

} // namespace ousia::ui
