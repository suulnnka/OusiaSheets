#pragma once

#include "core/model/CanvasObject.h"
#include "core/model/Chart.h"
#include "core/model/QueryTable.h"
#include "core/model/Sheet.h"
#include "core/model/StylePool.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ousia::core {

// Identity of one cell of a table.
struct CellKey {
    EntityId tableId = kInvalidId;
    EntityId rowId = kInvalidId;
    EntityId colId = kInvalidId;

    friend bool operator==(const CellKey&, const CellKey&) = default;

    struct Hash {
        std::size_t operator()(const CellKey& key) const noexcept
        {
            std::size_t hash = std::hash<EntityId>{}(key.tableId);
            for (const EntityId part : {key.rowId, key.colId}) {
                hash = hash * 1315423911U ^ std::hash<EntityId>{}(part);
            }
            return hash;
        }
    };
};

// Identity of one column of a table: where a formula lives (doc 04 section 2.1).
struct ColumnKey {
    EntityId tableId = kInvalidId;
    EntityId colId = kInvalidId;

    friend bool operator==(const ColumnKey&, const ColumnKey&) = default;

    struct Hash {
        std::size_t operator()(const ColumnKey& key) const noexcept
        {
            return std::hash<EntityId>{}(key.tableId) * 1315423911U ^ std::hash<EntityId>{}(key.colId);
        }
    };
};

// One user-defined ES module (custom_functions).
struct CustomFunction {
    std::int64_t id = 0;
    std::string name;
    std::string code;
    std::string description;
    bool enabled = true;
    std::int64_t updatedAt = 0;

    friend bool operator==(const CustomFunction&, const CustomFunction&) = default;
};

// A change applied to the in-memory document. The storage layer turns events
// into incremental writes, the UI uses them to repaint, and the formula engine
// learns which cells it must recompute.
struct DocumentChangeEvent {
    enum class Kind : std::uint8_t {
        CellsChanged,        // content/style/format of `cells` (and formula results)
        RowsChanged,         // `rowIds` were inserted or their record changed
        RowsRemoved,         // `rowIds` no longer exist
        ColsChanged,         // `colIds` were inserted or their record changed (formula included)
        ColsRemoved,
        TableOptionsChanged, // bands, defaults, theme, sort/filter/conditional rules
        MergedRangesChanged,
        ObjectChanged,       // geometry, name, z-order, payload, chart config, query result
        ObjectAdded,
        ObjectRemoved,
        SheetAdded,
        SheetChanged,        // name, background, grid flag
        SheetRemoved,
        SheetsReordered,
        SheetViewChanged,    // zoom/scroll: persisted but never undone
        StylesChanged,       // `poolIds` interned in the style pool
        FormatsChanged,
        CustomFunctionsChanged,
        SqlQueriesChanged,
        MetaChanged,         // `text` names the document_meta key
        DocumentReloaded,    // everything was replaced: reset views and engines
    };

    // What a RowsChanged event means for the rows it names. Every reader
    // treats the rows the same (their record is current); only the formula
    // engine cares about the difference, since new rows must be computed and
    // the neighbours of a reordered row change.
    enum class RowChange : std::uint8_t {
        Record,    // height, flags or style changed, or the table was renumbered
        Inserted,  // the rows are new to the table (or came back by undo)
        Reordered, // the rows changed their place among the others
    };

    // What a ColsChanged event means for the columns it names.
    enum class ColumnChange : std::uint8_t {
        Record,   // width, flags or style changed, or the table was renumbered
        Inserted, // the columns are new to the table (or came back by undo)
    };

    Kind kind = Kind::ObjectChanged;
    EntityId sheetId = kInvalidId;
    // Owning object; the table id for the Rows*/Cols*/Table*/Merged*/Cells kinds.
    EntityId objectId = kInvalidId;
    std::vector<CellKey> cells;
    std::vector<EntityId> rowIds;
    std::vector<EntityId> colIds;
    std::vector<std::int32_t> poolIds;
    std::string text;
    RowChange rowChange = RowChange::Record;
    ColumnChange colChange = ColumnChange::Record;

    static DocumentChangeEvent make(Kind kind, EntityId objectId = kInvalidId, EntityId sheetId = kInvalidId);
};

// Receives the events emitted while the document changes.
class DocumentChangeEventSink {
public:
    virtual ~DocumentChangeEventSink() = default;
    virtual void record(const DocumentChangeEvent& event) = 0;
};

class DocumentChangeEventCollector : public DocumentChangeEventSink {
public:
    void record(const DocumentChangeEvent& event) override { events.push_back(event); }
    void clear() { events.clear(); }

    std::vector<DocumentChangeEvent> events;
};

// Decoded document_meta keys that have a meaning for the application.
struct DocumentSettings {
    std::string title;
    std::string locale = "zh_CN";
    std::string defaultCurrency = "CNY";
    std::string defaultFontFamily = "Inter";
    double defaultFontSize = 12.0;
    bool autoRecalc = true;
    int jsTimeoutMs = 2000;
    int sqlTimeoutMs = 3000;
    EntityId activeSheetId = kInvalidId;

    friend bool operator==(const DocumentSettings&, const DocumentSettings&) = default;
};

// The single source of truth for an open workbook: sheets, canvas objects,
// style/format pools, custom functions, saved queries and document metadata.
//
// All state changes go through this class so that they are announced as
// DocumentChangeEvents (and thereby persisted). Methods that only read the
// model are const; nothing in the model is thread-safe by itself — the UI
// thread owns writes, background workers operate on snapshots.
class DocumentModel {
public:
    DocumentModel();
    ~DocumentModel();

    DocumentModel(const DocumentModel&) = delete;
    DocumentModel& operator=(const DocumentModel&) = delete;

    // Schema version this build reads and writes (PRAGMA user_version).
    // Version 1 kept formulas on cells (cells.formula_source); version 2 moved
    // them to the columns (table_cols.formula_source, doc 03 section 4);
    // version 3 gave every table exactly one header row, row 0, whose cells
    // live in header_cells apart from the data, and dropped the header
    // columns.
    static constexpr int kSchemaVersion = 3;
    static constexpr int kCellFormulaSchemaVersion = 1;
    static constexpr int kHeaderColumnSchemaVersion = 2;

    // ---- identity -------------------------------------------------------------------
    // Fresh id, never handed out before in this document.
    EntityId allocId();
    // Ids read from storage must be reserved so they are never reissued.
    void reserveId(EntityId id);

    // ---- style / format pools -------------------------------------------------------
    StylePool& styles() { return styles_; }
    const StylePool& styles() const { return styles_; }
    FormatPool& formats() { return formats_; }
    const FormatPool& formats() const { return formats_; }
    // Interns a record and records a pool event when it is new.
    std::int32_t internStyle(const CellStyle& style);
    std::int32_t internFormat(const CellFormat& format);
    // Registers a record under a stored id (loader); unrecorded.
    std::int32_t adoptStyle(std::int32_t id, const CellStyle& style) { return styles_.internWithId(id, style); }
    std::int32_t adoptFormat(std::int32_t id, const CellFormat& format) { return formats_.internWithId(id, format); }

    // ---- document settings ----------------------------------------------------------
    std::string meta(std::string_view key, std::string fallback = {}) const;
    void setMeta(std::string_view key, std::string_view value);
    // Every meta entry with a non-empty value, sorted by key.
    std::vector<std::pair<std::string, std::string>> metaItems() const;
    DocumentSettings settings() const;
    void setSettings(const DocumentSettings& settings);

    // ---- lookup ---------------------------------------------------------------------
    const std::vector<Sheet>& sheets() const { return sheets_; }
    Sheet* sheetById(EntityId id) const;
    Sheet* sheetByName(std::string_view name) const;

    CanvasObject* objectById(EntityId id) const;
    template <class T>
    T* objectById(EntityId id) const
    {
        return dynamic_cast<T*>(objectById(id));
    }
    Sheet* sheetOfObject(EntityId objectId) const;

    Table* tableById(EntityId id) const { return objectById<Table>(id); }
    QueryTable* queryTableById(EntityId id) const { return objectById<QueryTable>(id); }
    // Table or query table.
    Grid* gridById(EntityId id) const;
    Grid* gridByName(EntityId sheetId, std::string_view name) const;
    Grid* gridByQualifiedPath(std::string_view sheetName, std::string_view tableName) const;
    // Every table and query table of the document.
    std::vector<Grid*> grids() const;

    static bool isValidObjectName(std::string_view name);
    bool isObjectNameTaken(EntityId sheetId, std::string_view name, EntityId exceptId = kInvalidId) const;
    // *base, or "base 2", "base 3", ... until the name is free.
    std::string uniqueObjectName(EntityId sheetId, std::string_view base) const;
    std::string uniqueSheetName(std::string_view base) const;

    // ---- change reporting -----------------------------------------------------------
    void setEventSink(DocumentChangeEventSink* sink) { eventSink_ = sink; }
    DocumentChangeEventSink* eventSink() const { return eventSink_; }
    void note(const DocumentChangeEvent& event)
    {
        if (eventSink_ != nullptr) {
            eventSink_->record(event);
        }
    }
    // Reports direct (unrecorded) edits made through the object accessors.
    void noteCell(EntityId tableId, EntityId rowId, EntityId colId);
    void noteCells(EntityId tableId, const std::vector<CellKey>& cells);
    void noteObject(EntityId objectId);
    void noteRow(EntityId tableId, EntityId rowId);
    void noteRows(EntityId tableId, const std::vector<EntityId>& rowIds);
    // The same, for rows that were just inserted into the table or that
    // changed their place (paths that build rows outside insertRows /
    // moveRows, such as undo).
    void noteRowsInserted(EntityId tableId, const std::vector<EntityId>& rowIds);
    void noteRowsReordered(EntityId tableId, const std::vector<EntityId>& rowIds);
    void noteColumn(EntityId tableId, EntityId colId);
    // For columns that were just inserted outside insertColumns (undo).
    void noteColumnsInserted(EntityId tableId, const std::vector<EntityId>& colIds);
    void noteTableOptions(EntityId tableId);

    // ---- sheets ---------------------------------------------------------------------
    Sheet& addSheet(std::string name = {});
    // Appends a sheet with a stored id (loader); unrecorded.
    Sheet& adoptSheet(EntityId id, std::string name);
    // Refuses to remove the last remaining sheet.
    bool removeSheet(EntityId sheetId);
    bool renameSheet(EntityId sheetId, std::string_view name);
    bool moveSheet(EntityId sheetId, int newIndex);
    void setSheetAppearance(EntityId sheetId, std::string_view bgColor, bool showGrid);
    void setSheetView(EntityId sheetId, double zoom, double scrollX, double scrollY);

    // ---- objects --------------------------------------------------------------------
    Table& addTable(EntityId sheetId, std::string name, double x, double y, int rowCount, int colCount);
    // Attaches a caller-built object. An unset id is allocated, a missing or
    // duplicate name is replaced by a unique one based on the object type.
    template <class T>
    T& addObject(std::unique_ptr<T> object)
    {
        return attachObject(std::move(object), true);
    }
    // Attaches an object with its stored id (loader); unrecorded.
    template <class T>
    T& adoptObject(std::unique_ptr<T> object)
    {
        return attachObject(std::move(object), false);
    }
    bool removeObject(EntityId objectId);
    bool renameObject(EntityId objectId, std::string_view name);
    void setObjectBounds(EntityId objectId, Rect bounds);
    void setObjectRotation(EntityId objectId, double degrees);
    void setObjectLocked(EntityId objectId, bool locked);
    void setObjectVisible(EntityId objectId, bool visible);
    // Z-order among the objects of the sheet.
    bool bringToFront(EntityId objectId);
    bool sendToBack(EntityId objectId);
    bool bringForward(EntityId objectId);
    bool sendBackward(EntityId objectId);

    // ---- table structure ------------------------------------------------------------
    // Ids of the inserted rows/columns (empty when the table does not exist).
    std::vector<EntityId> insertRows(EntityId tableId, int pos, int count);
    std::vector<EntityId> insertColumns(EntityId tableId, int pos, int count);
    // Also drops merged ranges that touch the removed rows/columns.
    void removeRows(EntityId tableId, int pos, int count);
    void removeColumns(EntityId tableId, int pos, int count);
    // Moves [fromPos, fromPos + count) so that it starts at *toPos*.
    void moveRows(EntityId tableId, int fromPos, int count, int toPos);
    void moveColumns(EntityId tableId, int fromPos, int count, int toPos);
    // Restores a stored visual order (sorting).
    void reorderRows(EntityId tableId, const std::vector<EntityId>& rowIdsInOrder);
    void setRowHeight(EntityId tableId, int rowPos, double height);
    void setColumnWidth(EntityId tableId, int colPos, double width);
    void setRowHidden(EntityId tableId, int rowPos, bool hidden);
    void setColumnHidden(EntityId tableId, int colPos, bool hidden);
    void setRowFilteredOut(EntityId tableId, int rowPos, bool filteredOut);
    void setRowStyle(EntityId tableId, int rowPos, std::int32_t styleId);
    void setColumnStyle(EntityId tableId, int colPos, std::int32_t styleId);
    void setTableOptions(EntityId tableId, const Table::Options& options);
    void setSortRules(EntityId tableId, std::string json);
    void setFilterRules(EntityId tableId, std::string json);
    void setConditionalRules(EntityId tableId, std::string json);

    // ---- column formulas ---------------------------------------------------------------
    // Stores the formula of a column: *source* without the leading '=' and
    // *ir*, the compiled references as JSON ("" when the source does not
    // compile). An empty source makes the column a data column again.
    void setColumnFormula(EntityId tableId, EntityId colId, std::string source, std::string ir);

    // ---- cells ----------------------------------------------------------------------
    // Writable cell, created when missing. The change is recorded up front.
    Cell& cellAt(EntityId tableId, EntityId rowId, EntityId colId);
    Cell& cellAtPos(EntityId tableId, int rowPos, int colPos);
    void eraseCell(EntityId tableId, EntityId rowId, EntityId colId);
    // Removes the cell when it carries nothing (keeps the store sparse).
    void pruneCell(EntityId tableId, EntityId rowId, EntityId colId);
    void setCellStyle(EntityId tableId, EntityId rowId, EntityId colId, std::int32_t styleId);
    void setCellFormat(EntityId tableId, EntityId rowId, EntityId colId, std::int32_t formatId);

    // ---- merged cells ----------------------------------------------------------------
    // Refuses rectangles that cross a header/footer band.
    bool mergeCells(EntityId tableId, int startRow, int startCol, int endRow, int endCol);
    void unmergeCells(EntityId tableId, int rowPos, int colPos);

    // ---- query tables, scripts, saved queries ----------------------------------------
    void setQueryResult(EntityId queryTableId, QueryResult result);
    void setQueryError(EntityId queryTableId, std::string message);
    // Recomputes the derived column cache after columnFormatsJson changed.
    void refreshQueryTableCache(EntityId queryTableId);

    const std::vector<CustomFunction>& customFunctions() const { return customFunctions_; }
    void setCustomFunctions(std::vector<CustomFunction> functions);
    const std::vector<SavedSqlQuery>& sqlQueries() const { return sqlQueries_; }
    void setSqlQueries(std::vector<SavedSqlQuery> queries);

    // ---- lifecycle -------------------------------------------------------------------
    // Replaces everything with a new empty document holding one sheet and one
    // small table, and emits DocumentReloaded.
    void resetToNew();
    // Drops all content without emitting events (the loader fills the model
    // afterwards and emits DocumentReloaded itself).
    void clearAll();

private:
    template <class T>
    T& attachObject(std::unique_ptr<T> object, bool record)
    {
        if (object->id() == kInvalidId) {
            object->setId(allocId());
        }
        reserveId(object->id());
        Sheet* sheet = sheetById(object->sheetId());
        if (sheet == nullptr && !sheets_.empty()) {
            sheet = &sheets_.front();
            object->setSheetId(sheet->id);
        }
        const bool unnamed = object->name().empty();
        if (unnamed || sheet->isNameTaken(object->name(), object->id())) {
            object->setName(uniqueObjectName(sheet->id,
                unnamed ? std::string(objectBaseName(object->type())) : object->name()));
        }
        int maxZ = -1;
        for (const auto& other : sheet->objects) {
            maxZ = std::max(maxZ, other->zIndex());
        }
        object->setZIndex(maxZ + 1);

        T& attached = *object;
        objectIndex_[object->id()] = object.get();
        sheet->objects.push_back(std::move(object));
        attached.syncBounds();
        if (record) {
            note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::ObjectAdded, attached.id(), sheet->id));
        }
        return attached;
    }

    void renumberSheetOrderKeys();
    static bool crossesBand(int startPos, int endPos, int headerCount, int footerCount, int totalCount);
    void noteRowsAs(EntityId tableId, const std::vector<EntityId>& rowIds, DocumentChangeEvent::RowChange change);
    void noteColumnsAs(EntityId tableId, const std::vector<EntityId>& colIds, DocumentChangeEvent::ColumnChange change);

    std::vector<Sheet> sheets_;
    StylePool styles_;
    FormatPool formats_;
    std::vector<CustomFunction> customFunctions_;
    std::vector<SavedSqlQuery> sqlQueries_;
    std::unordered_map<std::string, std::string> meta_;
    EntityId nextId_ = 1;
    DocumentChangeEventSink* eventSink_ = nullptr;
    // id -> object for every sheet; objects live on the heap, so the pointers
    // stay valid while sheets are moved or reordered.
    std::unordered_map<EntityId, CanvasObject*> objectIndex_;
};

} // namespace ousia::core
