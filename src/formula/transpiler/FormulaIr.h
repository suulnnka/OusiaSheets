#pragma once

#include "core/json/Json.h"
#include "core/model/Document.h"
#include "core/types/EntityId.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ousia::formula {

// Where a formula lives.
struct Location {
    core::EntityId tableId = core::kInvalidId;
    int rowPos = -1;
    int colPos = -1;

    core::CellKey cellKey(const core::DocumentModel& document) const;
};

// One reference of a formula to document cells (doc 04 section 3.1). Every
// reference is stored with stable ids, so structural edits never require a
// formula to be recompiled: the display text is regenerated from the ids.
// Query tables have no stored ids; their positions + 1 act as pseudo ids.
struct RefSlot {
    enum class Kind : std::uint8_t {
        Cell,       // one cell
        Range,      // rectangle start..end
        ColRange,   // whole columns startCol..endCol
        RowRange,   // whole rows startRow..endRow
        TitleCell,  // the formula's own row in the column whose header reads `title`
        TitleRange, // the body cells of that column
    };

    Kind kind = Kind::Cell;
    int slot = 0;
    // The source spelled out the table name; rendering keeps it.
    bool explicitTable = false;
    core::EntityId tableId = core::kInvalidId;
    core::EntityId startRowId = core::kInvalidId;
    core::EntityId startColId = core::kInvalidId;
    core::EntityId endRowId = core::kInvalidId;
    core::EntityId endColId = core::kInvalidId;
    bool lockStartRow = false;
    bool lockStartCol = false;
    bool lockEndRow = false;
    bool lockEndCol = false;
    std::string title;
    // ColRange only: include the header and footer rows, as in ALL(B:B).
    bool includeBands = false;

    bool isSingleCell() const { return kind == Kind::Cell || kind == Kind::TitleCell; }

    core::Json toJson() const;
    // nullopt when the entry is malformed.
    static std::optional<RefSlot> fromJson(const core::Json& json, int slot);
};

// A compiled formula: a JavaScript template plus the references its
// placeholders stand for (cells.formula_ir_json).
struct FormulaIr {
    static constexpr int kVersion = 1;

    // false: a single expression; true: a statement block.
    bool blockMode = false;
    // JS source with __C(n) / __R(n) in place of the references.
    std::string text;
    std::vector<RefSlot> refs; // index == slot
    // RAND / NOW / ...: recomputed on every recalculation.
    bool usesVolatile = false;
    // Names of user-defined functions the formula calls.
    std::vector<std::string> customFunctions;

    core::Json toJson() const;
    // nullopt when the document is malformed or of an unknown version.
    static std::optional<FormulaIr> fromJson(const core::Json& json);
    static std::optional<FormulaIr> parse(std::string_view json);
    std::string serialize() const { return toJson().dump(); }
};

} // namespace ousia::formula
