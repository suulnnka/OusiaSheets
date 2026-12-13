#pragma once

#include "core/json/Json.h"
#include "core/model/CanvasObject.h"
#include "core/model/Grid.h"
#include "core/model/Style.h"
#include "core/model/StylePool.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ousia::core {

// Materialised result of a read-only SQL query (query_tables.cached_result_json).
struct QueryResult {
    std::vector<std::string> columns;
    std::vector<std::vector<CellValue>> rows;

    bool empty() const { return columns.empty() && rows.empty(); }
    void clear()
    {
        columns.clear();
        rows.clear();
    }

    Json toJson() const;
    static QueryResult fromJson(const Json& json);
};

// A saved entry of the SQL workbench (sql_queries).
struct SavedSqlQuery {
    std::int64_t id = 0;
    std::string name;
    std::string sqlText;
    std::string description;
    bool autoRefresh = true;
    std::int64_t updatedAt = 0;

    friend bool operator==(const SavedSqlQuery&, const SavedSqlQuery&) = default;
};

// Read-only SQL query result table on the canvas (doc 06 section 2.2). Its
// cells cannot be edited; the SQL engine refreshes the result.
//
// As a Grid it exposes one synthetic header row (position 0, the column
// names) followed by the data rows. Row/column "ids" are the positions + 1.
class QueryTable : public CanvasObject, public Grid {
public:
    QueryTable(EntityId id, EntityId sheetId, std::string name);

    // CanvasObject
    std::string displayText() const override { return name(); }
    void syncBounds() override;
    std::unique_ptr<CanvasObject> clone() const override;

    // Grid
    EntityId id() const override { return CanvasObject::id(); }
    const std::string& name() const override { return CanvasObject::name(); }
    int rowCount() const override { return static_cast<int>(result.rows.size()) + 1; }
    int colCount() const override { return static_cast<int>(result.columns.size()); }
    bool isQueryTable() const override { return true; }
    int rowPos(EntityId rowId) const override;
    int colPos(EntityId colId) const override;
    EntityId rowIdAt(int rowPos) const override
    {
        return rowPos >= 0 && rowPos < rowCount() ? static_cast<EntityId>(rowPos + 1) : kInvalidId;
    }
    EntityId colIdAt(int colPos) const override
    {
        return colPos >= 0 && colPos < colCount() ? static_cast<EntityId>(colPos + 1) : kInvalidId;
    }
    int headerRows() const override { return 1; }
    int headerCols() const override { return 0; }
    int footerRows() const override { return 0; }
    bool isRowHidden(int) const override { return false; }
    bool isColHidden(int colPos) const override;
    bool hasCell(int rowPos, int colPos) const override
    {
        return rowPos >= 0 && rowPos < rowCount() && colPos >= 0 && colPos < colCount();
    }
    const CellValue& valueAt(int rowPos, int colPos) const override;
    std::int32_t formatIdAt(int rowPos, int colPos) const override;
    EntityId columnByTitle(std::string_view title) const override;

    // Bound saved query, or kInvalidId when the table owns its SQL text.
    EntityId queryId = kInvalidId;
    std::string sqlText;
    bool autoRefresh = true;
    bool showTitle = true;
    bool alternatingRows = true;
    std::string themeJson = "{}";
    // query_tables.column_formats_json, keyed by column name:
    // { "<column name>": { "width": 140, "hidden": false, "format": <CellFormat JSON> } }
    std::string columnFormatsJson = "{}";
    QueryResult result;
    // Non-empty while the last run failed; the table then shows this text.
    std::string lastError;
    std::int64_t lastRunAt = 0;

    double defaultRowHeight = 26.0;
    double defaultColWidth = 108.0;

    // Installs a new result and keeps derived state (header values, column
    // cache) consistent. Do not assign `result` directly.
    void setResult(QueryResult value);
    // Rebuilds the per-column cache after the result or columnFormatsJson
    // changed. *pool resolves the per-column formats to pool ids.
    void refreshColumnCache(const FormatPool& pool);

    struct ColumnWidth {
        double value = 108.0;
        bool hidden = false;
    };
    // Derived state, same order as result.columns.
    std::vector<ColumnWidth> colWidths;
    std::vector<std::int32_t> formatIds;

    // Per-column settings. The width/hidden setters also update the derived
    // cache; call refreshColumnCache() after setColumnFormat().
    double columnWidth(int colPos) const;
    void setColumnWidth(int colPos, double width);
    void setColumnHidden(int colPos, bool hidden);
    // CellFormat JSON of a column (null when unset).
    Json columnFormat(int colPos) const;
    void setColumnFormat(int colPos, const Json& format);

    TableTheme theme() const;
    void setTheme(const TableTheme& value);

private:
    const std::string& columnName(int colPos) const;
    void writeColumnSetting(int colPos, std::string_view key, Json value);

    std::vector<CellValue> headerValues_;
};

} // namespace ousia::core
