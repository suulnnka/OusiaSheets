// What text typed into a cell means and how it is stored (PRD sections 4.3
// and 5): the input rules on top of the core input parser, and the two
// commands a commit runs.
//
// CellInput.h names core::CellKey and core::DocumentModel without including
// their headers, so the model header must come first.
#include "core/model/Document.h"
#include "ui/canvas/CellInput.h"

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "core/model/Table.h"
#include "core/value/InputParser.h"

namespace ousia::ui {

CellInput interpretCellInput(std::string_view text, const core::CellFormat& currentFormat)
{
    CellInput input;
    if (const std::optional<std::string> source = core::formulaSourceOf(text)) {
        input.kind = CellInput::Kind::Formula;
        input.formula = *source;
        return input;
    }
    const core::ParsedInput parsed = core::parseCellInput(text, currentFormat);
    input.kind = CellInput::Kind::Value;
    input.value = parsed.value;
    input.percentInput = parsed.percentInput;
    input.dateTimeInput = parsed.dateTimeInput;
    return input;
}

namespace {

// The format the cell carries right now (0 = automatic).
core::CellFormat currentFormatOf(const core::DocumentModel& document, const core::Table& table, const core::CellKey& key)
{
    if (const core::Cell* cell = table.cell(key.rowId, key.colId); cell != nullptr && cell->formatId != 0) {
        if (const core::CellFormat* format = document.formats().find(cell->formatId)) {
            return *format;
        }
    }
    return {};
}

} // namespace

bool commitCellInput(app::DocumentSession& session, const core::CellKey& cell, std::string_view text)
{
    core::Table* table = session.model().tableById(cell.tableId);
    if (table == nullptr || table->rowPos(cell.rowId) < 0 || table->colPos(cell.colId) < 0) {
        return false;
    }
    const core::CellFormat format = currentFormatOf(session.model(), *table, cell);
    const CellInput input = interpretCellInput(text, format);

    if (input.kind == CellInput::Kind::Formula) {
        return session.execute(std::make_unique<app::SetFormulasCommand>(
            std::vector{std::make_pair(cell, input.formula)}, /*allowInvalid=*/true));
    }

    // Leave the undo stack alone when the text would change nothing.
    const core::Cell* existing = table->cell(cell.rowId, cell.colId);
    if (input.value.isEmpty() && (existing == nullptr || existing->isBlank())) {
        return true;
    }
    const bool unchanged = existing != nullptr && !existing->isFormula() && existing->value == input.value
        && !input.percentInput;
    if (unchanged) {
        return true;
    }

    // "12.5%" stores 0.125 and moves the cell to the percent format.
    std::int32_t percentFormatId = 0;
    if (input.percentInput && input.value.numeric().has_value()) {
        const core::CellFormat percent = core::CellFormat::defaultsFor(core::FormatKind::Percent);
        percentFormatId = session.model().formats().lookup(percent);
        if (percentFormatId == 0) {
            percentFormatId = session.model().internFormat(percent);
        }
    }

    if (!session.execute(std::make_unique<app::EditCellsCommand>(std::vector{std::make_pair(cell, input.value)}))) {
        return false;
    }
    if (percentFormatId != 0) {
        if (!session.execute(std::make_unique<app::SetCellStylesCommand>(std::vector{cell}, -1, percentFormatId))) {
            return false;
        }
    }
    return true;
}

std::string editableText(const core::DocumentModel& document, const core::Cell& cell)
{
    (void)document;
    if (cell.isFormula()) {
        return "=" + cell.formula;
    }
    return cell.value.toPlainString();
}

} // namespace ousia::ui
