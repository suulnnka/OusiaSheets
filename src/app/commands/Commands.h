#pragma once

#include "app/Command.h"

#include "core/model/CanvasObject.h"
#include "core/model/Cell.h"
#include "core/model/Document.h"

#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace ousia::app {

// The commands of the application: one class per user action (doc 02
// section 4). The UI creates them, DocumentSession::execute() runs them.
//
// Conventions
// - Positions are visual positions (row 0 is the top row) as they are when
//   execute() runs. Whatever a command must find again later (its own row,
//   the rows it moved) is stored as ids.
// - execute() returns false with *error* set when the action is impossible;
//   the model is then unchanged. undo() restores the previous state, also in
//   ids: a row that comes back keeps its id, so references to it heal.
// - Labels are Chinese and name what was done: "插入 2 行", "编辑单元格 B3".
// - A command that edits exactly one target returns a merge id derived from
//   it, so that typing over the same cell or dragging the same divider again
//   folds into one undo step.

// ---- cells ----------------------------------------------------------------------------------

// Replaces cell content with literal values: what typing into a cell,
// pasting values and clearing produce. core::CellValue{} empties the cell;
// style and format stay. The data rows of a formula column are computed, not
// typed: they are left alone, and the command refuses when they were all it
// was asked to write.
class EditCellsCommand : public ICommand {
public:
    explicit EditCellsCommand(std::vector<std::pair<core::CellKey, core::CellValue>> cells);

    std::string label() const override;
    std::uint64_t mergeId() const override;
    bool tryMerge(const ICommand& next) override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    std::vector<std::pair<core::CellKey, core::CellValue>> cells_;
    // The cells as they were before the last execute(), keyed by cell.
    std::vector<std::pair<core::CellKey, std::optional<core::Cell>>> previous_;
};

// Sets or replaces the formula of a column (doc 04 section 2.1); *source* is
// the text after the "=" (a leading "=" is dropped), empty to clear the
// formula. A cleared column is a data column again. Either way the values its
// data rows showed before — what the user had typed, or what an earlier
// formula computed — are what undo puts back.
// *allowInvalid* stores a source that does not compile, so that the data rows
// show #SYNTAX! and the user can repair it in place, as the column formula
// editor does; otherwise such a source refuses the whole command.
class SetColumnFormulaCommand : public ICommand {
public:
    explicit SetColumnFormulaCommand(core::ColumnKey column, std::string source, bool allowInvalid = false);

    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::ColumnKey column_;
    std::string source_;
    // The formula as it was before the last execute().
    std::string previousSource_;
    std::string previousIr_;
    // The data row cells that showed something, by cell: nullopt when the
    // sparse store did not hold the cell.
    std::vector<std::pair<core::CellKey, std::optional<core::Cell>>> previousCells_;
    bool allowInvalid_ = false;
};

// Sets the style and/or the number format of cells; -1 leaves a property as it is.
class SetCellStylesCommand : public ICommand {
public:
    explicit SetCellStylesCommand(std::vector<core::CellKey> cells, std::int32_t styleId, std::int32_t formatId);

    std::string label() const override;
    std::uint64_t mergeId() const override;
    bool tryMerge(const ICommand& next) override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    std::vector<core::CellKey> cells_;
    std::int32_t styleId_ = -1;
    std::int32_t formatId_ = -1;
    std::vector<std::pair<core::CellKey, std::pair<std::int32_t, std::int32_t>>> previous_;
};

// Merges the rectangle into one cell. Refused when it crosses a header or
// footer band or is a single cell.
class MergeCellsCommand : public ICommand {
public:
    MergeCellsCommand(core::EntityId tableId, int startRow, int startCol, int endRow, int endCol);

    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    int startRow_, startCol_, endRow_, endCol_;
    core::EntityId mergedId_ = core::kInvalidId;
    // Ranges that the merge replaced, undone by merging them again.
    std::vector<core::MergedRange> replaced_;
};

// Splits merged ranges given by id.
class UnmergeCellsCommand : public ICommand {
public:
    explicit UnmergeCellsCommand(core::EntityId tableId, std::vector<core::EntityId> mergedRangeIds);

    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    std::vector<core::MergedRange> ranges_;
    bool first_ = true;
};

// ---- rows and columns -----------------------------------------------------------------------

class InsertRowsCommand : public ICommand {
public:
    // *pos* in [0, rowCount]: the rows appear above position pos.
    InsertRowsCommand(core::EntityId tableId, int pos, int count);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    int pos_;
    int count_;
    std::vector<core::EntityId> inserted_;
};

class InsertColumnsCommand : public ICommand {
public:
    InsertColumnsCommand(core::EntityId tableId, int pos, int count);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    int pos_;
    int count_;
    std::vector<core::EntityId> inserted_;
};

// Removes the rows and their cells. Undo brings them back with the same ids,
// heights, flags, styles and content, and the merged ranges that touched them.
class RemoveRowsCommand : public ICommand {
public:
    RemoveRowsCommand(core::EntityId tableId, int pos, int count);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    int pos_;
    int count_;
    // One record per removed row, in visual order.
    struct RemovedRow {
        core::Table::Row row;
    };
    std::vector<RemovedRow> removed_;
    std::vector<core::MergedRange> merged_;
};

class RemoveColumnsCommand : public ICommand {
public:
    RemoveColumnsCommand(core::EntityId tableId, int pos, int count);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    int pos_;
    int count_;
    std::vector<core::Table::Column> removed_;
    // Cells of the removed columns, keyed by row and column id.
    std::vector<std::pair<core::CellKey, core::Cell>> cells_;
    std::vector<core::MergedRange> merged_;
};

// Moves [fromPos, fromPos + count) so that it starts at toPos.
class MoveRowsCommand : public ICommand {
public:
    MoveRowsCommand(core::EntityId tableId, int fromPos, int count, int toPos);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    int fromPos_, count_, toPos_;
    std::vector<core::EntityId> moved_;
};

class MoveColumnsCommand : public ICommand {
public:
    MoveColumnsCommand(core::EntityId tableId, int fromPos, int count, int toPos);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    int fromPos_, count_, toPos_;
    std::vector<core::EntityId> moved_;
};

// Sets heights of rows given by position at execute time.
class ResizeRowsCommand : public ICommand {
public:
    explicit ResizeRowsCommand(core::EntityId tableId, std::vector<std::pair<int, double>> heightByPos);
    std::string label() const override;
    std::uint64_t mergeId() const override;
    bool tryMerge(const ICommand& next) override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    std::vector<std::pair<int, double>> heightByPos_;
    // Row id -> height before the change and after it.
    std::vector<std::tuple<core::EntityId, double, double>> heights_;
};

class ResizeColumnsCommand : public ICommand {
public:
    explicit ResizeColumnsCommand(core::EntityId tableId, std::vector<std::pair<int, double>> widthByPos);
    std::string label() const override;
    std::uint64_t mergeId() const override;
    bool tryMerge(const ICommand& next) override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    std::vector<std::pair<int, double>> widthByPos_;
    std::vector<std::tuple<core::EntityId, double, double>> widths_;
};

class SetRowsHiddenCommand : public ICommand {
public:
    SetRowsHiddenCommand(core::EntityId tableId, std::vector<int> positions, bool hidden);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    std::vector<int> positions_;
    bool hidden_;
    std::vector<std::pair<core::EntityId, bool>> previous_;
};

class SetColumnsHiddenCommand : public ICommand {
public:
    SetColumnsHiddenCommand(core::EntityId tableId, std::vector<int> positions, bool hidden);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    std::vector<int> positions_;
    bool hidden_;
    std::vector<std::pair<core::EntityId, bool>> previous_;
};

// Hides rows by filter ("筛选").
class SetRowsFilteredOutCommand : public ICommand {
public:
    SetRowsFilteredOutCommand(core::EntityId tableId, std::vector<int> positions, bool filteredOut);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    std::vector<int> positions_;
    bool filteredOut_;
    std::vector<std::pair<core::EntityId, bool>> previous_;
};

// Restores a stored visual order (the result of sorting).
class ReorderRowsCommand : public ICommand {
public:
    ReorderRowsCommand(core::EntityId tableId, std::vector<core::EntityId> rowIdsInOrder);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    std::vector<core::EntityId> order_;
    std::vector<core::EntityId> previous_;
};

// ---- tables ---------------------------------------------------------------------------------

// Bands, flags, defaults and theme of a table.
class SetTableOptionsCommand : public ICommand {
public:
    SetTableOptionsCommand(core::EntityId tableId, core::Table::Options options);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    core::Table::Options options_;
    core::Table::Options previous_;
};

// The JSON rule lists of a table.
class SetTableRulesCommand : public ICommand {
public:
    enum class Rules { Sort, Filter, Conditional };
    SetTableRulesCommand(core::EntityId tableId, Rules rules, std::string json);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId tableId_;
    Rules rules_;
    std::string json_;
    std::string previous_;
};

// ---- objects --------------------------------------------------------------------------------

// Builds a table outside the document, ready for AddObjectCommand: rows and
// columns with ids from the document, default sizes and synced bounds.
std::unique_ptr<core::Table> makeTable(const core::DocumentModel& model, core::EntityId sheetId, std::string name,
    double x, double y, int rowCount, int colCount);

// Puts an object on its sheet. An unset id is allocated at the first run and
// kept, so that undo and redo show the same object. A table carries its
// column formulas with it (see copyObject).
class AddObjectCommand : public ICommand {
public:
    explicit AddObjectCommand(std::unique_ptr<core::CanvasObject> object);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

    core::EntityId objectId() const { return object_->id(); }

private:
    std::unique_ptr<core::CanvasObject> object_;
};

// Takes objects off their sheets. Undo brings them back as they were: same
// ids, sheet and place in the z-order.
class RemoveObjectsCommand : public ICommand {
public:
    explicit RemoveObjectsCommand(std::vector<core::EntityId> objectIds);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    std::vector<core::EntityId> ids_;
    // Off the sheet, the objects live here.
    std::vector<std::unique_ptr<core::CanvasObject>> removed_;
    std::vector<int> zIndexes_;
};

// Swaps an object for *replacement*, which carries its id: a chart with
// another configuration, a text box with other text, a query table with
// another statement. Geometry, name and z-order are those of the replacement.
class ReplaceObjectCommand : public ICommand {
public:
    explicit ReplaceObjectCommand(std::unique_ptr<core::CanvasObject> replacement);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    std::unique_ptr<core::CanvasObject> replacement_;
    std::unique_ptr<core::CanvasObject> previous_;
    int zIndex_ = 0;
};

// Moves and resizes objects on the canvas.
class SetObjectBoundsCommand : public ICommand {
public:
    explicit SetObjectBoundsCommand(std::vector<std::pair<core::EntityId, core::Rect>> bounds);
    std::string label() const override;
    std::uint64_t mergeId() const override;
    bool tryMerge(const ICommand& next) override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    std::vector<std::pair<core::EntityId, core::Rect>> bounds_;
    std::vector<std::pair<core::EntityId, core::Rect>> previous_;
};

class RotateObjectCommand : public ICommand {
public:
    RotateObjectCommand(core::EntityId objectId, double degrees);
    std::string label() const override;
    std::uint64_t mergeId() const override;
    bool tryMerge(const ICommand& next) override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId objectId_;
    double degrees_;
    double previous_ = 0.0;
};

// Stacks the objects of a sheet bottom to top.
class SetObjectOrderCommand : public ICommand {
public:
    SetObjectOrderCommand(core::EntityId sheetId, std::vector<core::EntityId> bottomToTop);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId sheetId_;
    std::vector<core::EntityId> order_;
    std::vector<std::pair<core::EntityId, int>> previous_;
};

class RenameObjectCommand : public ICommand {
public:
    RenameObjectCommand(core::EntityId objectId, std::string name);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId objectId_;
    std::string name_;
    std::string previous_;
};

class SetObjectsLockedCommand : public ICommand {
public:
    SetObjectsLockedCommand(std::vector<core::EntityId> objectIds, bool locked);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    std::vector<core::EntityId> ids_;
    bool locked_;
    std::vector<std::pair<core::EntityId, bool>> previous_;
};

class SetObjectsVisibleCommand : public ICommand {
public:
    SetObjectsVisibleCommand(std::vector<core::EntityId> objectIds, bool visible);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    std::vector<core::EntityId> ids_;
    bool visible_;
    std::vector<std::pair<core::EntityId, bool>> previous_;
};

// ---- sheets ---------------------------------------------------------------------------------

class AddSheetCommand : public ICommand {
public:
    // An empty name gives "工作表 N".
    explicit AddSheetCommand(std::string name = {});
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

    core::EntityId sheetId() const { return sheetId_; }

private:
    std::string name_;
    core::EntityId sheetId_ = core::kInvalidId;
};

// Removes a sheet with everything on it. Undo brings the sheet, its objects
// and its place among the sheets back. The last sheet cannot be removed.
class RemoveSheetCommand : public ICommand {
public:
    explicit RemoveSheetCommand(core::EntityId sheetId);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId sheetId_;
    std::string name_;
    int index_ = 0;
    std::string bgColor_;
    bool showGrid_ = true;
    std::vector<std::unique_ptr<core::CanvasObject>> objects_;
};

// Puts a copy of a sheet, with everything on it, right after it. The copies
// have ids of their own and their formulas read the copied tables, so the two
// sheets are independent. Undo takes the copy away; redo brings it back.
class DuplicateSheetCommand : public ICommand {
public:
    explicit DuplicateSheetCommand(core::EntityId sheetId);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

    // Valid once executed.
    core::EntityId copyId() const { return copyId_; }

private:
    core::EntityId sheetId_;
    core::EntityId copyId_ = core::kInvalidId;
    std::string name_;
    // The copies as they go on the sheet, bottom to top.
    std::vector<std::unique_ptr<core::CanvasObject>> objects_;
};

class RenameSheetCommand : public ICommand {
public:
    RenameSheetCommand(core::EntityId sheetId, std::string name);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId sheetId_;
    std::string name_;
    std::string previous_;
};

class MoveSheetCommand : public ICommand {
public:
    MoveSheetCommand(core::EntityId sheetId, int newIndex);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId sheetId_;
    int newIndex_;
    int previous_ = 0;
};

class SetSheetAppearanceCommand : public ICommand {
public:
    SetSheetAppearanceCommand(core::EntityId sheetId, std::string bgColor, bool showGrid);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::EntityId sheetId_;
    std::string bgColor_;
    bool showGrid_;
    std::string previousColor_;
    bool previousGrid_ = true;
};

// ---- document -------------------------------------------------------------------------------

// Title, locale, recalculation mode and the sandbox limits.
class SetDocumentSettingsCommand : public ICommand {
public:
    explicit SetDocumentSettingsCommand(core::DocumentSettings settings);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    core::DocumentSettings settings_;
    core::DocumentSettings previous_;
};

// Replaces the script library as a whole.
class SetCustomFunctionsCommand : public ICommand {
public:
    explicit SetCustomFunctionsCommand(std::vector<core::CustomFunction> functions);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    std::vector<core::CustomFunction> functions_;
    std::vector<core::CustomFunction> previous_;
};

// Replaces the saved queries of the SQL workbench.
class SetSqlQueriesCommand : public ICommand {
public:
    explicit SetSqlQueriesCommand(std::vector<core::SavedSqlQuery> queries);
    std::string label() const override;
    bool execute(CommandContext& ctx, std::string& error) override;
    void undo(CommandContext& ctx) override;

private:
    std::vector<core::SavedSqlQuery> queries_;
    std::vector<core::SavedSqlQuery> previous_;
};

} // namespace ousia::app
