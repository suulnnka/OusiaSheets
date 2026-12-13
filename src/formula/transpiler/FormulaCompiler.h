#pragma once

#include "formula/transpiler/FormulaIr.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace ousia::core {
class Grid;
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
    // Inclusive positions; row1 > row2 when the reference is currently empty.
    int row1 = -1;
    int row2 = -1;
    int col1 = -1;
    int col2 = -1;

    bool isSingleCell() const { return row1 == row2 && col1 == col2; }
    bool isEmpty() const { return row1 > row2 || col1 > col2; }
};

// Compiles formula sources into the reference IR and back again (doc 04
// sections 2 and 3).
//
// The stored template keeps the user's spelling. References appear as
// __C(n) / __R(n); the argument thunks of IFERROR & friends appear as the
// markers __T1( / __T2, / __T3). executable() turns a template into the
// JavaScript the sandbox runs, renderSource() turns it back into what the
// user typed.
class FormulaCompiler {
public:
    struct Environment {
        const core::DocumentModel* document = nullptr;
        Location where;
        // Names of user-defined functions and modules that formulas may call.
        std::vector<std::string> customFunctions;
        std::vector<std::string> customModules;
    };

    // *source* is the formula text without the leading '='.
    static CompileResult compile(std::string_view source, const Environment& env);

    // JavaScript body for the sandbox: the template with placeholders and
    // thunk markers resolved.
    static std::string executable(const FormulaIr& ir);

    // Human-readable source of a stored IR as it reads at *where* right now
    // (ids resolved to row numbers and table names; dangling -> "#REF!").
    static std::string renderSource(const core::DocumentModel& document, const FormulaIr& ir, const Location& where);

    // The rendered source together with the byte ranges of its references.
    static std::vector<PillSpan> pillSpans(const core::DocumentModel& document, const FormulaIr& ir,
        const Location& where, std::string* renderedText = nullptr);

    // Copy / autofill: the IR as it must read once the formula has moved
    // from *from* to *to*. Unlocked references follow the move and become
    // dangling (#REF!) when that pushes them out of the table.
    static FormulaIr shifted(const core::DocumentModel& document, const FormulaIr& ir, const Location& from,
        const Location& to);

    // Rectangle a reference covers. Nullopt when its table, anchors or title
    // no longer exist.
    static std::optional<ReferenceBounds> resolveReference(const core::DocumentModel& document, const RefSlot& ref,
        const Location& where);
    // Same for a known grid; *formulaRow* is the row of the formula (for
    // "@[title]" references), -1 when unknown.
    static std::optional<ReferenceBounds> resolveReference(const core::Grid& grid, const RefSlot& ref, int formulaRow);

    // True when *name* needs single quotes to be used as a table name.
    static bool needsQuoting(std::string_view name);

    // A rectangle of cells by visual position; the wholeColumns / wholeRows
    // forms stand for every cell of the columns / rows it names.
    struct CellRect {
        int row1 = 0;
        int col1 = 0;
        int row2 = 0;
        int col2 = 0;
        bool wholeRows = false;
        bool wholeColumns = false;
    };
    // Which edges of a reference keep their place when the formula is copied.
    struct ReferenceLocks {
        bool startRow = false;
        bool startCol = false;
        bool endRow = false;
        bool endCol = false;
    };

    // How a formula at *where* spells a reference to *rect* of the grid
    // *gridId* (what the editor inserts when the user picks cells): "B2",
    // "B2:C5", "B:B", "3:5", "收入表::B2", "'2026 收入'::B2:B4". The table is
    // named when it is not the formula's own, or always when *explicitTable*
    // is set. Empty when the rectangle is empty or outside the grid.
    // (The overloads exist because a default argument cannot name a nested
    // class before the enclosing one is complete.)
    static std::string referenceText(const core::DocumentModel& document, const Location& where, core::EntityId gridId,
        const CellRect& rect, bool explicitTable = false);
    static std::string referenceText(const core::DocumentModel& document, const Location& where, core::EntityId gridId,
        const CellRect& rect, const ReferenceLocks& locks, bool explicitTable = false);
};

} // namespace ousia::formula
