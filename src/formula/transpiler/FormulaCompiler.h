#pragma once

#include "formula/transpiler/FormulaIr.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ousia::core {
class Grid;
class Table;
class DocumentModel;
}

namespace ousia::formula {

// A reference in a text: for the editor's pills. The offsets are bytes in
// whichever text they were made for.
struct PillSpan {
    std::size_t start = 0;
    std::size_t length = 0;
    int slot = 0;
};

struct CompileResult {
    bool ok = false;
    FormulaIr ir;
    // Description of the lexical error, empty when ok.
    std::string error;
    std::size_t errorOffset = 0;
    // Where each reference stands in the source as it was compiled, for the
    // editor to colour it while the user types.
    std::vector<PillSpan> sourceSpans;
};

// The cell rectangle a reference points at right now.
struct ReferenceBounds {
    const core::Grid* grid = nullptr;
    // Inclusive positions; row1 > row2 when the reference is currently empty
    // (a row offset that reaches past the first or last data row).
    int row1 = -1;
    int row2 = -1;
    int col1 = -1;
    int col2 = -1;

    bool isSingleCell() const { return row1 == row2 && col1 == col2; }
    bool isEmpty() const { return row1 > row2 || col1 > col2; }
};

// Compiles column formula sources into the reference IR and back again (doc
// 04 sections 2 and 3).
//
// The stored template keeps the user's spelling. References appear as
// __C(n) / __R(n); the argument thunks of IFERROR & friends appear as the
// markers __T1( / __T2, / __T3. executable() turns a template into the
// JavaScript the sandbox runs, renderSource() turns it back into what the
// user typed.
class FormulaCompiler {
public:
    struct Environment {
        const core::DocumentModel* document = nullptr;
        // The column the formula belongs to (colPos) and the row its
        // references are resolved for while it is compiled (rowPos).
        Location where;
        // Names of user-defined functions and modules that formulas may call.
        std::vector<std::string> customFunctions;
        std::vector<std::string> customModules;
        // Every name the sandbox defines as a global (Math, Date, SUM, ...):
        // a column title that collides with one has to be bracketed.
        const std::vector<std::string>* globalNames = nullptr;
    };

    // *source* is the formula text without the leading '='.
    static CompileResult compile(std::string_view source, const Environment& env);

    // JavaScript body for the sandbox: the template with placeholders and
    // thunk markers resolved.
    static std::string executable(const FormulaIr& ir);

    // Human-readable source of a stored IR as it reads right now (ids
    // resolved to row numbers, letters and titles; dangling -> "#REF!").
    // *globalNames* decides when a title needs brackets, as in compile().
    static std::string renderSource(const core::DocumentModel& document, const FormulaIr& ir, const Location& where,
        const std::vector<std::string>& globalNames = {});

    // The rendered source together with the byte ranges of its references.
    static std::vector<PillSpan> pillSpans(const core::DocumentModel& document, const FormulaIr& ir,
        const Location& where, const std::vector<std::string>& globalNames, std::string* renderedText = nullptr);
    static std::vector<PillSpan> pillSpans(const core::DocumentModel& document, const FormulaIr& ir,
        const Location& where, std::string* renderedText = nullptr);

    // Rectangle a reference covers. Nullopt when its table, anchors and
    // column no longer exist (a dangling reference).
    static std::optional<ReferenceBounds> resolveReference(const core::DocumentModel& document, const RefSlot& ref,
        const Location& where);
    // Same for a known grid; *formulaRow* is the data row the formula is
    // computed for (-1 or a band row: the first data row).
    static std::optional<ReferenceBounds> resolveReference(const core::Grid& grid, const RefSlot& ref, int formulaRow);

    // True when *name* needs single quotes to be used as a table name.
    static bool needsQuoting(std::string_view name);

    // True when a column title can be written without brackets in a formula
    // of its table: an identifier that is neither a JavaScript word, a cell
    // name nor one of the globals.
    static bool titleNeedsBrackets(std::string_view title, const std::vector<std::string>& globalNames);

    // A rectangle of cells by visual position; wholeColumns stands for every
    // data row of the columns it names.
    struct CellRect {
        int row1 = 0;
        int col1 = 0;
        int row2 = 0;
        int col2 = 0;
        bool wholeColumns = false;
    };

    // How a formula of *where* spells a reference to *rect* of the grid
    // *gridId* (what the editor inserts when the user picks cells): "B2",
    // "B2:C5", "B:B", "收入表::B2", "'2026 收入'::B2:B4", "收入表::B:B". The
    // table is named when it is not the formula's own, or always when
    // *explicitTable* is set. Empty when the rectangle is empty or outside
    // the grid.
    static std::string referenceText(const core::DocumentModel& document, const Location& where, core::EntityId gridId,
        const CellRect& rect, bool explicitTable = false);

    // The relative reference to column *colPos* of the formula's own table:
    // its header title when it has one, else its letter; "*$N" / "$-N" for a
    // row offset. Empty when the position is outside the table.
    static std::string columnReferenceText(const core::DocumentModel& document, const Location& where, int colPos,
        int rowDelta = 0, const std::vector<std::string>& globalNames = {});

    // A column formula copied to another column: the IR as it must read once
    // the formula of *from* belongs to *to*. The columns of the formula's own
    // table — read row by row (B, B$1) or as a whole (B:B) — follow the move
    // by the same column distance, in the target table, and become dangling
    // (#REF!) where that leaves them; cells named by their coordinates and
    // everything of another table keep pointing where they did.
    static FormulaIr shifted(const core::DocumentModel& document, const FormulaIr& ir, const core::ColumnKey& from,
        const core::ColumnKey& to);

    // The IR with its table, row and column ids passed through *map*: the
    // formulas of a copied table read the copies of what they used to read.
    static FormulaIr translated(const FormulaIr& ir, const std::function<core::EntityId(core::EntityId)>& map);
};

} // namespace ousia::formula
