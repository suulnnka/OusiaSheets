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

// Where a formula is evaluated: the column it belongs to and the data row it
// is computed for — the row the editor previews while the formula is edited.
struct Location {
    core::EntityId tableId = core::kInvalidId;
    int rowPos = -1;
    int colPos = -1;

    // The column the formula of *where* belongs to.
    core::ColumnKey columnKey(const core::DocumentModel& document) const;
};

// One reference of a column formula to document cells (doc 04 section 3.1).
// Every reference is stored with stable ids, so structural edits never require
// a formula to be recompiled: the display text is regenerated from the ids.
// Query tables have no stored ids; their positions + 1 act as pseudo ids.
struct RefSlot {
    enum class Kind : std::uint8_t {
        ColRel,   // a column of the formula's own table, so many data rows away: `单价`, `B$1`, `[余额]$-2`
        CellAbs,  // one cell by its name: `B2`, `税率表::B2`
        RangeAbs, // a rectangle by its corner names: `A2:C10`, `销售表::B2:B20`
        ColRange, // whole columns: `B:B`, `金额:金额`, `销售表::[金额]`
    };

    Kind kind = Kind::CellAbs;
    int slot = 0;
    // The source spelled out the table name; rendering keeps it.
    bool explicitTable = false;
    core::EntityId tableId = core::kInvalidId;
    // ColRel: the column read, and how many data rows away from the row being
    // computed it is read (0 = this row, -1 = `B$1` the row above, +1 = `B$-1`
    // the row below).
    core::EntityId colId = core::kInvalidId;
    std::int32_t rowDelta = 0;
    // ColRel / ColRange: the column was named by its header title, not by its
    // letter; rendering keeps to that.
    bool useHeaderName = false;
    // CellAbs: the cell as row_id / col_id. RangeAbs: its corners. ColRange:
    // start_col_id .. end_col_id.
    core::EntityId rowId = core::kInvalidId;
    core::EntityId startRowId = core::kInvalidId;
    core::EntityId startColId = core::kInvalidId;
    core::EntityId endRowId = core::kInvalidId;
    core::EntityId endColId = core::kInvalidId;
    // ColRange only: include the header and footer rows, as in ALL(B:B).
    bool includeBands = false;

    // Read through __C(slot); the other kinds through __R(slot).
    bool isSingleValue() const { return kind == Kind::ColRel || kind == Kind::CellAbs; }

    core::Json toJson() const;
    // nullopt when the entry is malformed.
    static std::optional<RefSlot> fromJson(const core::Json& json, int slot);
};

// A compiled column formula: a JavaScript template plus the references its
// placeholders stand for (table_cols.formula_ir_json).
struct FormulaIr {
    static constexpr int kVersion = 2;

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
