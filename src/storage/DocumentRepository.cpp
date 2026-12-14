#include "storage/DocumentRepository.h"

#include "core/crypto/Sha256.h"
#include "core/json/Json.h"
#include "core/model/CanvasObject.h"
#include "core/model/Chart.h"
#include "core/model/Document.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"
#include "core/types/ErrorCode.h"
#include "core/util/Clock.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ousia::storage {

namespace {

using core::CellKey;
using core::DocumentChangeEvent;
using core::EntityId;
using core::kInvalidId;

// ---- SQL ----------------------------------------------------------------------------------
// Every write is an UPSERT (ON CONFLICT ... DO UPDATE). REPLACE or a
// delete+insert on a parent row would fire ON DELETE CASCADE and wipe the
// children it was only supposed to refresh.

constexpr const char* kSheetUpsert =
    "INSERT INTO sheets(id, name, order_key, bg_color, show_grid, zoom, scroll_x, scroll_y, created_at, updated_at)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)"
    " ON CONFLICT(id) DO UPDATE SET name=excluded.name, order_key=excluded.order_key,"
    " bg_color=excluded.bg_color, show_grid=excluded.show_grid, zoom=excluded.zoom,"
    " scroll_x=excluded.scroll_x, scroll_y=excluded.scroll_y, created_at=excluded.created_at,"
    " updated_at=excluded.updated_at";

constexpr const char* kObjectUpsert =
    "INSERT INTO canvas_objects(id, sheet_id, obj_type, name, x, y, width, height, rotation,"
    " z_index, locked, visible, payload_json)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13)"
    " ON CONFLICT(id) DO UPDATE SET sheet_id=excluded.sheet_id, obj_type=excluded.obj_type,"
    " name=excluded.name, x=excluded.x, y=excluded.y, width=excluded.width, height=excluded.height,"
    " rotation=excluded.rotation, z_index=excluded.z_index, locked=excluded.locked,"
    " visible=excluded.visible, payload_json=excluded.payload_json";

constexpr const char* kTableUpsert =
    "INSERT INTO tables(object_id, footer_rows, freeze_header_rows, show_title, alternating_rows,"
    " default_row_height, default_col_width, theme_json, sort_rules_json, filter_rules_json)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)"
    " ON CONFLICT(object_id) DO UPDATE SET footer_rows=excluded.footer_rows,"
    " freeze_header_rows=excluded.freeze_header_rows, show_title=excluded.show_title,"
    " alternating_rows=excluded.alternating_rows, default_row_height=excluded.default_row_height,"
    " default_col_width=excluded.default_col_width, theme_json=excluded.theme_json,"
    " sort_rules_json=excluded.sort_rules_json, filter_rules_json=excluded.filter_rules_json";

constexpr const char* kRowUpsert =
    "INSERT INTO table_rows(id, table_id, order_key, height, hidden, filtered_out, default_style_id)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)"
    " ON CONFLICT(id) DO UPDATE SET table_id=excluded.table_id, order_key=excluded.order_key,"
    " height=excluded.height, hidden=excluded.hidden, filtered_out=excluded.filtered_out,"
    " default_style_id=excluded.default_style_id";

constexpr const char* kColUpsert =
    "INSERT INTO table_cols(id, table_id, order_key, width, hidden, default_style_id, formula_source,"
    " formula_ir_json)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)"
    " ON CONFLICT(id) DO UPDATE SET table_id=excluded.table_id, order_key=excluded.order_key,"
    " width=excluded.width, hidden=excluded.hidden, default_style_id=excluded.default_style_id,"
    " formula_source=excluded.formula_source, formula_ir_json=excluded.formula_ir_json";

constexpr const char* kCellUpsert =
    "INSERT INTO cells(table_id, row_id, col_id, value_type, num_value, raw_text,"
    " cached_type, cached_num, cached_text, error_code, error_message, style_id,"
    " format_id, control_json, updated_at)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15)"
    " ON CONFLICT(table_id, row_id, col_id) DO UPDATE SET value_type=excluded.value_type,"
    " num_value=excluded.num_value, raw_text=excluded.raw_text, cached_type=excluded.cached_type,"
    " cached_num=excluded.cached_num, cached_text=excluded.cached_text, error_code=excluded.error_code,"
    " error_message=excluded.error_message, style_id=excluded.style_id, format_id=excluded.format_id,"
    " control_json=excluded.control_json, updated_at=excluded.updated_at";

constexpr const char* kCellDelete =
    "DELETE FROM cells WHERE table_id = ?1 AND row_id = ?2 AND col_id = ?3";

// The header row's cells (row 0), one per column, live in their own table.
constexpr const char* kHeaderCellUpsert =
    "INSERT INTO header_cells(table_id, col_id, value_type, num_value, raw_text, error_code, error_message,"
    " style_id, format_id, control_json, updated_at)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)"
    " ON CONFLICT(table_id, col_id) DO UPDATE SET value_type=excluded.value_type, num_value=excluded.num_value,"
    " raw_text=excluded.raw_text, error_code=excluded.error_code, error_message=excluded.error_message,"
    " style_id=excluded.style_id, format_id=excluded.format_id, control_json=excluded.control_json,"
    " updated_at=excluded.updated_at";

constexpr const char* kHeaderCellDelete = "DELETE FROM header_cells WHERE table_id = ?1 AND col_id = ?2";

constexpr const char* kRowDelete = "DELETE FROM table_rows WHERE id = ?1";
constexpr const char* kColDelete = "DELETE FROM table_cols WHERE id = ?1";

constexpr const char* kMergedInsert =
    "INSERT INTO merged_ranges(id, table_id, start_row_id, start_col_id, end_row_id, end_col_id)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6)";

constexpr const char* kConditionalInsert =
    "INSERT INTO conditional_rules(id, table_id, scope_json, priority, rule_kind, rule_expr,"
    " style_id, enabled) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)";

constexpr const char* kChartUpsert =
    "INSERT INTO charts(object_id, chart_type, title, source_spec_json, config_json)"
    " VALUES(?1, ?2, ?3, ?4, ?5)"
    " ON CONFLICT(object_id) DO UPDATE SET chart_type=excluded.chart_type, title=excluded.title,"
    " source_spec_json=excluded.source_spec_json, config_json=excluded.config_json";

constexpr const char* kQueryTableUpsert =
    "INSERT INTO query_tables(object_id, query_id, sql_text, auto_refresh, show_title,"
    " alternating_rows, column_formats_json, theme_json, cached_result_json, last_error, last_run_at)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)"
    " ON CONFLICT(object_id) DO UPDATE SET query_id=excluded.query_id, sql_text=excluded.sql_text,"
    " auto_refresh=excluded.auto_refresh, show_title=excluded.show_title,"
    " alternating_rows=excluded.alternating_rows, column_formats_json=excluded.column_formats_json,"
    " theme_json=excluded.theme_json, cached_result_json=excluded.cached_result_json,"
    " last_error=excluded.last_error, last_run_at=excluded.last_run_at";

constexpr const char* kStyleUpsert =
    "INSERT INTO cell_styles(id, hash, style_json) VALUES(?1, ?2, ?3)"
    " ON CONFLICT(id) DO UPDATE SET hash=excluded.hash, style_json=excluded.style_json";

constexpr const char* kFormatUpsert =
    "INSERT INTO cell_formats(id, hash, format_kind, options_json) VALUES(?1, ?2, ?3, ?4)"
    " ON CONFLICT(id) DO UPDATE SET hash=excluded.hash, format_kind=excluded.format_kind,"
    " options_json=excluded.options_json";

constexpr const char* kFunctionUpsert =
    "INSERT INTO custom_functions(id, name, code, description, enabled, updated_at)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6)"
    " ON CONFLICT(id) DO UPDATE SET name=excluded.name, code=excluded.code,"
    " description=excluded.description, enabled=excluded.enabled, updated_at=excluded.updated_at";

constexpr const char* kSqlQueryUpsert =
    "INSERT INTO sql_queries(id, name, sql_text, description, auto_refresh, updated_at)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6)"
    " ON CONFLICT(id) DO UPDATE SET name=excluded.name, sql_text=excluded.sql_text,"
    " description=excluded.description, auto_refresh=excluded.auto_refresh,"
    " updated_at=excluded.updated_at";

constexpr const char* kMetaUpsert =
    "INSERT INTO document_meta(key, value) VALUES(?1, ?2)"
    " ON CONFLICT(key) DO UPDATE SET value=excluded.value";

constexpr const char* kObjectDelete = "DELETE FROM canvas_objects WHERE id = ?1";
constexpr const char* kSheetDelete = "DELETE FROM sheets WHERE id = ?1";

// ---- statement helpers ----------------------------------------------------------------------

core::Status sqlFailure(const char* sql, const std::string& message)
{
    return core::Status::failure(std::string_view(sql), message);
}

// Prepares *sql* once, applies *bind* once and steps once.
template <typename Bind>
core::Status runOnce(const SqliteConnection& db, const char* sql, Bind&& bind)
{
    std::string error;
    Statement stmt = db.prepare(sql, &error);
    if (!stmt.isValid()) {
        return sqlFailure(sql, error);
    }
    bind(stmt);
    if (!stmt.step(&error) && !error.empty()) {
        return sqlFailure(sql, error);
    }
    return core::Status::success();
}

// Streams every row of *sql* into *rowFn* (one statement, no N+1 queries).
template <typename RowFn>
core::Status queryRows(const SqliteConnection& db, const char* sql, RowFn&& rowFn)
{
    std::string error;
    Statement stmt = db.prepare(sql, &error);
    if (!stmt.isValid()) {
        return sqlFailure(sql, error);
    }
    while (stmt.step(&error)) {
        rowFn(stmt);
    }
    if (!error.empty()) {
        return sqlFailure(sql, error);
    }
    return core::Status::success();
}

void bindId(Statement& stmt, int index, EntityId id)
{
    if (id != kInvalidId) {
        stmt.bind(index, static_cast<std::int64_t>(id));
    } else {
        stmt.bind(index, nullptr);
    }
}

// A pool id of 0 means "inherit" and is stored as NULL (0 would violate the
// foreign key because pool row ids start at 1).
void bindPoolId(Statement& stmt, int index, std::int32_t id)
{
    if (id > 0) {
        stmt.bind(index, id);
    } else {
        stmt.bind(index, nullptr);
    }
}

void bindText(Statement& stmt, int index, const std::string& text)
{
    if (!text.empty()) {
        stmt.bind(index, text);
    } else {
        stmt.bind(index, nullptr);
    }
}

void bindBool(Statement& stmt, int index, bool value)
{
    stmt.bind(index, value ? 1 : 0);
}

// Deletes rows whose integer id is listed in *ids* (chunked IN lists).
core::Status deleteIds(SqliteConnection& db, const char* tableName, const std::vector<std::int64_t>& ids,
    std::size_t& removed)
{
    static constexpr std::size_t kChunkSize = 500;
    removed = 0;
    if (ids.empty()) {
        return core::Status::success();
    }
    std::string error;
    for (std::size_t start = 0; start < ids.size(); start += kChunkSize) {
        const std::size_t count = std::min(kChunkSize, ids.size() - start);
        std::string sql = std::string("DELETE FROM ") + tableName + " WHERE id IN (?1";
        for (std::size_t i = 2; i <= count; ++i) {
            sql += ", ?" + std::to_string(i);
        }
        sql += ")";
        Statement chunk = db.prepare(sql, &error);
        if (!chunk.isValid()) {
            return sqlFailure(sql.c_str(), error);
        }
        for (std::size_t i = 0; i < count; ++i) {
            chunk.bind(static_cast<int>(i + 1), ids[start + i]);
        }
        if (!chunk.step(&error) && !error.empty()) {
            return sqlFailure(sql.c_str(), error);
        }
        removed += static_cast<std::size_t>(db.changes());
    }
    return core::Status::success();
}

// Deletes the rows of *tableName* whose id is not in *keepIds*.
core::Status pruneMissingIds(SqliteConnection& db, const char* tableName,
    const std::unordered_set<std::int64_t>& keepIds)
{
    std::vector<std::int64_t> stale;
    const std::string select = std::string("SELECT id FROM ") + tableName;
    if (const core::Status status = queryRows(db, select.c_str(), [&](const Statement& stmt) {
            const std::int64_t id = stmt.int64(0);
            if (keepIds.find(id) == keepIds.end()) {
                stale.push_back(id);
            }
        }); !status.ok) {
        return status;
    }
    std::size_t removed = 0;
    return deleteIds(db, tableName, stale, removed);
}

// ---- value / cell conversion ------------------------------------------------------------------

// Numeric payloads (number/boolean/date-time/duration) share one column,
// strings and JSON go to the text column, errors use the error columns.
void bindValue(Statement& stmt, int typeIndex, int numIndex, int textIndex, int errorCodeIndex,
    int errorMessageIndex, const core::CellValue& value)
{
    using core::CellValueType;
    const CellValueType type = value.type();
    stmt.bind(typeIndex, static_cast<int>(type));
    switch (type) {
    case CellValueType::Number:
    case CellValueType::DateTime:
    case CellValueType::Duration:
        stmt.bind(numIndex, value.number());
        stmt.bind(textIndex, nullptr);
        stmt.bind(errorCodeIndex, 0);
        stmt.bind(errorMessageIndex, nullptr);
        break;
    case CellValueType::Boolean:
        stmt.bind(numIndex, value.boolean() ? 1.0 : 0.0);
        stmt.bind(textIndex, nullptr);
        stmt.bind(errorCodeIndex, 0);
        stmt.bind(errorMessageIndex, nullptr);
        break;
    case CellValueType::String:
    case CellValueType::Json:
        stmt.bind(numIndex, nullptr);
        stmt.bind(textIndex, value.text());
        stmt.bind(errorCodeIndex, 0);
        stmt.bind(errorMessageIndex, nullptr);
        break;
    case CellValueType::Error:
        stmt.bind(numIndex, nullptr);
        stmt.bind(textIndex, nullptr);
        stmt.bind(errorCodeIndex, static_cast<int>(value.errorCode()));
        stmt.bind(errorMessageIndex, value.errorMessage());
        break;
    case CellValueType::Empty:
    case CellValueType::Computed:
        stmt.bind(numIndex, nullptr);
        stmt.bind(textIndex, nullptr);
        stmt.bind(errorCodeIndex, 0);
        stmt.bind(errorMessageIndex, nullptr);
        break;
    }
}

// Parameter layout of kCellUpsert.
enum CellParam {
    pTableId = 1,
    pRowId = 2,
    pColId = 3,
    pValueType = 4,
    pNumValue = 5,
    pRawText = 6,
    pCachedType = 7,
    pCachedNum = 8,
    pCachedText = 9,
    pErrorCode = 10,
    pErrorMessage = 11,
    pStyleId = 12,
    pFormatId = 13,
    pControlJson = 14,
    pUpdatedAt = 15,
};

// *computed* marks the data row cell of a formula column: its value is the
// result the engine cached (cells.value_type = 6, the result in cached_*).
// Every other cell is a literal.
void bindCell(Statement& stmt, EntityId tableId, EntityId rowId, EntityId colId, const core::Cell& cell,
    std::int64_t now, bool computed)
{
    stmt.bind(pTableId, static_cast<std::int64_t>(tableId));
    stmt.bind(pRowId, static_cast<std::int64_t>(rowId));
    stmt.bind(pColId, static_cast<std::int64_t>(colId));
    if (computed) {
        stmt.bind(pValueType, static_cast<int>(core::CellValueType::Computed));
        stmt.bind(pNumValue, nullptr);
        stmt.bind(pRawText, nullptr);
        bindValue(stmt, pCachedType, pCachedNum, pCachedText, pErrorCode, pErrorMessage, cell.value);
    } else {
        bindValue(stmt, pValueType, pNumValue, pRawText, pErrorCode, pErrorMessage, cell.value);
        stmt.bind(pCachedType, 0);
        stmt.bind(pCachedNum, nullptr);
        stmt.bind(pCachedText, nullptr);
    }
    bindPoolId(stmt, pStyleId, cell.styleId);
    bindPoolId(stmt, pFormatId, cell.formatId);
    bindText(stmt, pControlJson, cell.controlJson);
    stmt.bind(pUpdatedAt, now);
}

// Rebuilds a CellValue from its stored columns; the error columns are shared
// between literal and cached error results.
core::CellValue readValue(int rawType, double num, const std::string& text, int errorCode,
    const std::string& errorMessage)
{
    using core::CellValueType;
    if (rawType < 0 || rawType > static_cast<int>(CellValueType::Json)) {
        return core::CellValue();
    }
    switch (static_cast<CellValueType>(rawType)) {
    case CellValueType::Number: return core::CellValue::number(num);
    case CellValueType::Boolean: return core::CellValue::boolean(num != 0.0);
    case CellValueType::DateTime: return core::CellValue::dateTimeMs(num);
    case CellValueType::Duration: return core::CellValue::durationMs(num);
    case CellValueType::String: return core::CellValue::text(text);
    case CellValueType::Json: return core::CellValue::json(text);
    case CellValueType::Error:
        // Mirror CellValue::errorCode(): out-of-range codes read as #JS_ERR!.
        if (errorCode <= 0 || errorCode > static_cast<int>(core::ErrorCode::SqlCycle)) {
            return core::CellValue::error(core::ErrorCode::RuntimeError, errorMessage);
        }
        return core::CellValue::error(static_cast<core::ErrorCode>(errorCode), errorMessage);
    case CellValueType::Empty:
    case CellValueType::Computed:
        break;
    }
    return core::CellValue();
}

// Column layout of the cells SELECT used by the loader.
enum CellColumn {
    cTableId = 0,
    cRowId = 1,
    cColId = 2,
    cValueType = 3,
    cNumValue = 4,
    cRawText = 5,
    cCachedType = 6,
    cCachedNum = 7,
    cCachedText = 8,
    cErrorCode = 9,
    cErrorMessage = 10,
    cStyleId = 11,
    cFormatId = 12,
    cControlJson = 13,
};

void fillCell(const Statement& stmt, core::Cell& cell)
{
    const int valueType = static_cast<int>(stmt.int64(cValueType));
    const int errorCode = static_cast<int>(stmt.int64(cErrorCode));
    const std::string errorMessage = stmt.text(cErrorMessage);
    if (valueType == static_cast<int>(core::CellValueType::Computed)) {
        // The cached result of a formula column's data row.
        cell.value = readValue(static_cast<int>(stmt.int64(cCachedType)), stmt.real(cCachedNum),
            stmt.text(cCachedText), errorCode, errorMessage);
    } else {
        cell.value = readValue(valueType, stmt.real(cNumValue), stmt.text(cRawText), errorCode, errorMessage);
    }
    cell.styleId = stmt.isNull(cStyleId) ? 0 : static_cast<std::int32_t>(stmt.int64(cStyleId));
    cell.formatId = stmt.isNull(cFormatId) ? 0 : static_cast<std::int32_t>(stmt.int64(cFormatId));
    cell.controlJson = stmt.text(cControlJson);
}

// A header cell is always a literal: value, style, format and control.
void bindHeaderCell(Statement& stmt, EntityId tableId, EntityId colId, const core::Cell& cell, std::int64_t now)
{
    stmt.bind(1, static_cast<std::int64_t>(tableId));
    stmt.bind(2, static_cast<std::int64_t>(colId));
    bindValue(stmt, 3, 4, 5, 6, 7, cell.value);
    bindPoolId(stmt, 8, cell.styleId);
    bindPoolId(stmt, 9, cell.formatId);
    bindText(stmt, 10, cell.controlJson);
    stmt.bind(11, now);
}

// Column layout of the header_cells SELECT used by the loader.
enum HeaderCellColumn {
    hTableId = 0,
    hColId = 1,
    hValueType = 2,
    hNumValue = 3,
    hRawText = 4,
    hErrorCode = 5,
    hErrorMessage = 6,
    hStyleId = 7,
    hFormatId = 8,
    hControlJson = 9,
};

void fillHeaderCell(const Statement& stmt, core::Cell& cell)
{
    cell.value = readValue(static_cast<int>(stmt.int64(hValueType)), stmt.real(hNumValue), stmt.text(hRawText),
        static_cast<int>(stmt.int64(hErrorCode)), stmt.text(hErrorMessage));
    cell.styleId = stmt.isNull(hStyleId) ? 0 : static_cast<std::int32_t>(stmt.int64(hStyleId));
    cell.formatId = stmt.isNull(hFormatId) ? 0 : static_cast<std::int32_t>(stmt.int64(hFormatId));
    cell.controlJson = stmt.text(hControlJson);
}

// ---- conditional rules and merged ranges ------------------------------------------------------

// Row form of one conditional rule between Table::conditionalRulesJson and
// the conditional_rules table (JSON format documented in DocumentRepository.h).
struct ConditionalRuleRow {
    EntityId id = kInvalidId;
    std::string scopeJson;
    std::int64_t priority = 0;
    std::string kind;
    std::string expr;
    std::int32_t styleId = 0;
    bool enabled = true;
};

std::vector<ConditionalRuleRow> parseConditionalRules(const std::string& json)
{
    std::vector<ConditionalRuleRow> rows;
    const auto parsed = core::Json::parse(json);
    if (!parsed || !parsed->isArray()) {
        return rows;
    }
    for (const auto& entry : parsed->elements()) {
        ConditionalRuleRow row;
        row.id = static_cast<EntityId>(entry["id"].toInt());
        row.priority = entry["priority"].toInt();
        row.kind = entry["kind"].toString();
        row.expr = entry["expr"].toString();
        row.styleId = static_cast<std::int32_t>(entry["styleId"].toInt());
        row.enabled = entry["enabled"].toBool(true);
        const core::Json& scope = entry["scope"];
        row.scopeJson = scope.isObject() ? scope.dump() : "{}";
        // A rule needs an id, a style to highlight with and a predicate.
        if (row.id != kInvalidId && row.styleId > 0 && !row.kind.empty()) {
            rows.push_back(std::move(row));
        }
    }
    return rows;
}

core::Status rewriteConditionalRules(SqliteConnection& db, EntityId tableId, const std::string& json)
{
    static constexpr const char* kDelete = "DELETE FROM conditional_rules WHERE table_id = ?1";
    if (const core::Status status = runOnce(db, kDelete, [tableId](Statement& stmt) {
            stmt.bind(1, static_cast<std::int64_t>(tableId));
        }); !status.ok) {
        return status;
    }
    std::string error;
    Statement stmt = db.prepare(kConditionalInsert, &error);
    if (!stmt.isValid()) {
        return sqlFailure(kConditionalInsert, error);
    }
    for (const ConditionalRuleRow& row : parseConditionalRules(json)) {
        stmt.bind(1, static_cast<std::int64_t>(row.id));
        stmt.bind(2, static_cast<std::int64_t>(tableId));
        stmt.bind(3, row.scopeJson);
        stmt.bind(4, row.priority);
        stmt.bind(5, row.kind);
        stmt.bind(6, row.expr);
        stmt.bind(7, row.styleId);
        stmt.bind(8, row.enabled ? 1 : 0);
        if (!stmt.step(&error) && !error.empty()) {
            return sqlFailure(kConditionalInsert, error);
        }
        stmt.reset();
    }
    return core::Status::success();
}

core::Status rewriteMergedRanges(SqliteConnection& db, const core::Table& table)
{
    static constexpr const char* kDelete = "DELETE FROM merged_ranges WHERE table_id = ?1";
    if (const core::Status status = runOnce(db, kDelete, [tableId = table.id()](Statement& stmt) {
            stmt.bind(1, static_cast<std::int64_t>(tableId));
        }); !status.ok) {
        return status;
    }
    std::string error;
    Statement stmt = db.prepare(kMergedInsert, &error);
    if (!stmt.isValid()) {
        return sqlFailure(kMergedInsert, error);
    }
    for (const core::MergedRange& range : table.mergedRanges) {
        stmt.bind(1, static_cast<std::int64_t>(range.id));
        stmt.bind(2, static_cast<std::int64_t>(table.id()));
        stmt.bind(3, static_cast<std::int64_t>(range.startRowId));
        stmt.bind(4, static_cast<std::int64_t>(range.startColId));
        stmt.bind(5, static_cast<std::int64_t>(range.endRowId));
        stmt.bind(6, static_cast<std::int64_t>(range.endColId));
        if (!stmt.step(&error) && !error.empty()) {
            return sqlFailure(kMergedInsert, error);
        }
        stmt.reset();
    }
    return core::Status::success();
}

// ---- record binders (shared by single upserts and batch loops) ---------------------------------

void bindSheetRecord(Statement& stmt, const core::Sheet& sheet)
{
    stmt.bind(1, static_cast<std::int64_t>(sheet.id));
    stmt.bind(2, sheet.name);
    stmt.bind(3, sheet.orderKey);
    stmt.bind(4, sheet.bgColor);
    bindBool(stmt, 5, sheet.showGrid);
    stmt.bind(6, sheet.zoom);
    stmt.bind(7, sheet.scrollX);
    stmt.bind(8, sheet.scrollY);
    stmt.bind(9, sheet.createdAt);
    stmt.bind(10, sheet.updatedAt);
}

void bindObjectRecord(Statement& stmt, const core::CanvasObject& object)
{
    stmt.bind(1, static_cast<std::int64_t>(object.id()));
    stmt.bind(2, static_cast<std::int64_t>(object.sheetId()));
    stmt.bind(3, core::objectTypeName(object.type()));
    stmt.bind(4, object.name());
    stmt.bind(5, object.x());
    stmt.bind(6, object.y());
    stmt.bind(7, object.width());
    stmt.bind(8, object.height());
    stmt.bind(9, object.rotation());
    stmt.bind(10, object.zIndex());
    bindBool(stmt, 11, object.isLocked());
    bindBool(stmt, 12, object.isVisible());
    stmt.bind(13, object.payload().dump());
}

void bindTableRowRecord(Statement& stmt, const core::Table& table)
{
    stmt.bind(1, static_cast<std::int64_t>(table.id()));
    stmt.bind(2, table.options.footerRows);
    bindBool(stmt, 3, table.options.freezeHeaderRows);
    bindBool(stmt, 4, table.options.showTitle);
    bindBool(stmt, 5, table.options.alternatingRows);
    stmt.bind(6, table.options.defaultRowHeight);
    stmt.bind(7, table.options.defaultColWidth);
    stmt.bind(8, core::tableThemeToJson(table.options.theme).dump());
    stmt.bind(9, table.sortRulesJson);
    stmt.bind(10, table.filterRulesJson);
}

void bindRowRecord(Statement& stmt, EntityId tableId, const core::Table::Row& row)
{
    stmt.bind(1, static_cast<std::int64_t>(row.id));
    stmt.bind(2, static_cast<std::int64_t>(tableId));
    stmt.bind(3, row.orderKey);
    stmt.bind(4, row.height);
    bindBool(stmt, 5, row.hidden);
    bindBool(stmt, 6, row.filteredOut);
    bindPoolId(stmt, 7, row.styleId);
}

void bindColRecord(Statement& stmt, EntityId tableId, const core::Table::Column& column)
{
    stmt.bind(1, static_cast<std::int64_t>(column.id));
    stmt.bind(2, static_cast<std::int64_t>(tableId));
    stmt.bind(3, column.orderKey);
    stmt.bind(4, column.width);
    bindBool(stmt, 5, column.hidden);
    bindPoolId(stmt, 6, column.styleId);
    bindText(stmt, 7, column.formulaSource);
    bindText(stmt, 8, column.formulaIr);
}

void bindStyleRecord(Statement& stmt, std::int32_t id, const core::CellStyle& style)
{
    const std::string json = core::cellStyleToJson(style).dump();
    stmt.bind(1, id);
    stmt.bind(2, core::Sha256::hex(json));
    stmt.bind(3, json);
}

void bindFormatRecord(Statement& stmt, std::int32_t id, const core::CellFormat& format)
{
    // The hash covers the whole format (kind + options), matching the dedup
    // key of the in-memory format pool.
    const std::string json = core::cellFormatToJson(format).dump();
    stmt.bind(1, id);
    stmt.bind(2, core::Sha256::hex(json));
    stmt.bind(3, core::formatKindName(format.kind));
    stmt.bind(4, core::formatOptionsToJson(format.options).dump());
}

void bindChartRecord(Statement& stmt, const core::Chart& chart)
{
    stmt.bind(1, static_cast<std::int64_t>(chart.id()));
    stmt.bind(2, chart.chartType);
    stmt.bind(3, chart.title);
    stmt.bind(4, chart.sourceSpecJson);
    stmt.bind(5, chart.configJson);
}

void bindQueryTableRecord(Statement& stmt, const core::QueryTable& table)
{
    stmt.bind(1, static_cast<std::int64_t>(table.id()));
    bindId(stmt, 2, table.queryId);
    stmt.bind(3, table.sqlText);
    bindBool(stmt, 4, table.autoRefresh);
    bindBool(stmt, 5, table.showTitle);
    bindBool(stmt, 6, table.alternatingRows);
    stmt.bind(7, table.columnFormatsJson);
    stmt.bind(8, table.themeJson);
    stmt.bind(9, table.result.toJson().dump());
    bindText(stmt, 10, table.lastError);
    stmt.bind(11, table.lastRunAt);
}

void bindFunctionRecord(Statement& stmt, const core::CustomFunction& function)
{
    stmt.bind(1, function.id);
    stmt.bind(2, function.name);
    stmt.bind(3, function.code);
    stmt.bind(4, function.description);
    bindBool(stmt, 5, function.enabled);
    stmt.bind(6, function.updatedAt);
}

void bindSqlQueryRecord(Statement& stmt, const core::SavedSqlQuery& query)
{
    stmt.bind(1, query.id);
    stmt.bind(2, query.name);
    stmt.bind(3, query.sqlText);
    stmt.bind(4, query.description);
    bindBool(stmt, 5, query.autoRefresh);
    stmt.bind(6, query.updatedAt);
}

// ---- small writers -----------------------------------------------------------------------------

core::Status upsertSheet(SqliteConnection& db, const core::Sheet& sheet)
{
    return runOnce(db, kSheetUpsert, [&sheet](Statement& stmt) { bindSheetRecord(stmt, sheet); });
}

core::Status upsertObject(SqliteConnection& db, const core::CanvasObject& object)
{
    return runOnce(db, kObjectUpsert, [&object](Statement& stmt) { bindObjectRecord(stmt, object); });
}

core::Status upsertTableRow(SqliteConnection& db, const core::Table& table)
{
    return runOnce(db, kTableUpsert, [&table](Statement& stmt) { bindTableRowRecord(stmt, table); });
}

core::Status upsertStyle(SqliteConnection& db, std::int32_t id, const core::CellStyle& style)
{
    return runOnce(db, kStyleUpsert, [id, &style](Statement& stmt) { bindStyleRecord(stmt, id, style); });
}

core::Status upsertFormat(SqliteConnection& db, std::int32_t id, const core::CellFormat& format)
{
    return runOnce(db, kFormatUpsert, [id, &format](Statement& stmt) { bindFormatRecord(stmt, id, format); });
}

core::Status upsertChart(SqliteConnection& db, const core::Chart& chart)
{
    return runOnce(db, kChartUpsert, [&chart](Statement& stmt) { bindChartRecord(stmt, chart); });
}

core::Status upsertQueryTable(SqliteConnection& db, const core::QueryTable& table)
{
    return runOnce(db, kQueryTableUpsert, [&table](Statement& stmt) { bindQueryTableRecord(stmt, table); });
}

// Upserts every model row and deletes the rows the model dropped. The deletes
// must be real deletes (query_tables.query_id is ON DELETE SET NULL), which is
// why these small tables are not simply truncated and refilled.
core::Status syncCustomFunctions(SqliteConnection& db, const std::vector<core::CustomFunction>& functions)
{
    std::string error;
    Statement stmt = db.prepare(kFunctionUpsert, &error);
    if (!stmt.isValid()) {
        return sqlFailure(kFunctionUpsert, error);
    }
    std::unordered_set<std::int64_t> keepIds;
    for (const core::CustomFunction& function : functions) {
        keepIds.insert(function.id);
        bindFunctionRecord(stmt, function);
        if (!stmt.step(&error) && !error.empty()) {
            return sqlFailure(kFunctionUpsert, error);
        }
        stmt.reset();
    }
    return pruneMissingIds(db, "custom_functions", keepIds);
}

core::Status syncSqlQueries(SqliteConnection& db, const std::vector<core::SavedSqlQuery>& queries)
{
    std::string error;
    Statement stmt = db.prepare(kSqlQueryUpsert, &error);
    if (!stmt.isValid()) {
        return sqlFailure(kSqlQueryUpsert, error);
    }
    std::unordered_set<std::int64_t> keepIds;
    for (const core::SavedSqlQuery& query : queries) {
        keepIds.insert(query.id);
        bindSqlQueryRecord(stmt, query);
        if (!stmt.step(&error) && !error.empty()) {
            return sqlFailure(kSqlQueryUpsert, error);
        }
        stmt.reset();
    }
    return pruneMissingIds(db, "sql_queries", keepIds);
}

core::Status upsertMeta(SqliteConnection& db, std::string_view key, std::string_view value)
{
    return runOnce(db, kMetaUpsert, [&key, &value](Statement& stmt) {
        stmt.bind(1, key);
        stmt.bind(2, value);
    });
}

// Writes every non-empty meta entry of the model, whatever the key.
core::Status writeMeta(SqliteConnection& db, const core::DocumentModel& model)
{
    for (const auto& [key, value] : model.metaItems()) {
        if (!value.empty()) {
            if (const core::Status status = upsertMeta(db, key, value); !status.ok) {
                return status;
            }
        }
    }
    return core::Status::success();
}

// Stores one header cell as the model holds it: upserted while it carries
// something, deleted once it is blank (the store stays sparse).
core::Status putHeaderCell(SqliteConnection& db, const core::Table& table, EntityId colId, const core::Cell& cell,
    std::int64_t now)
{
    if (cell.isBlank()) {
        return runOnce(db, kHeaderCellDelete, [tableId = table.id(), colId](Statement& stmt) {
            stmt.bind(1, static_cast<std::int64_t>(tableId));
            stmt.bind(2, static_cast<std::int64_t>(colId));
        });
    }
    return runOnce(db, kHeaderCellUpsert, [&](Statement& stmt) { bindHeaderCell(stmt, table.id(), colId, cell, now); });
}

core::Status writeHeaderCells(SqliteConnection& db, const core::Table& table, std::int64_t now)
{
    for (const core::Table::Column& column : table.cols) {
        if (const core::Status status = putHeaderCell(db, table, column.id, column.header, now); !status.ok) {
            return status;
        }
    }
    return core::Status::success();
}

// Writes the complete structure and cells of one table (rows, columns, cells,
// header cells, merged ranges). Used by saveAll and for freshly added tables.
core::Status writeTableContent(SqliteConnection& db, const core::Table& table, std::int64_t now)
{
    {
        std::string error;
        Statement stmt = db.prepare(kRowUpsert, &error);
        if (!stmt.isValid()) {
            return sqlFailure(kRowUpsert, error);
        }
        for (const core::Table::Row& row : table.rows) {
            bindRowRecord(stmt, table.id(), row);
            if (!stmt.step(&error) && !error.empty()) {
                return sqlFailure(kRowUpsert, error);
            }
            stmt.reset();
        }
    }
    {
        std::string error;
        Statement stmt = db.prepare(kColUpsert, &error);
        if (!stmt.isValid()) {
            return sqlFailure(kColUpsert, error);
        }
        for (const core::Table::Column& column : table.cols) {
            bindColRecord(stmt, table.id(), column);
            if (!stmt.step(&error) && !error.empty()) {
                return sqlFailure(kColUpsert, error);
            }
            stmt.reset();
        }
    }
    {
        std::string error;
        Statement stmt = db.prepare(kCellUpsert, &error);
        if (!stmt.isValid()) {
            return sqlFailure(kCellUpsert, error);
        }
        for (const core::Table::Row& row : table.rows) {
            for (const auto& [colId, cell] : row.cells) {
                if (cell.isBlank()) {
                    continue; // the store stays sparse
                }
                bindCell(stmt, table.id(), row.id, colId, cell, now, table.isComputed(table.rowPos(row.id), table.colPos(colId)));
                if (!stmt.step(&error) && !error.empty()) {
                    return sqlFailure(kCellUpsert, error);
                }
                stmt.reset();
            }
        }
    }
    if (const core::Status status = writeHeaderCells(db, table, now); !status.ok) {
        return status;
    }
    return rewriteMergedRanges(db, table);
}

core::Status writePools(SqliteConnection& db, const core::DocumentModel& model)
{
    for (std::int32_t id = 1; id <= model.styles().maxId(); ++id) {
        if (const core::CellStyle* style = model.styles().find(id)) {
            if (const core::Status status = upsertStyle(db, id, *style); !status.ok) {
                return status;
            }
        }
    }
    for (std::int32_t id = 1; id <= model.formats().maxId(); ++id) {
        if (const core::CellFormat* format = model.formats().find(id)) {
            if (const core::Status status = upsertFormat(db, id, *format); !status.ok) {
                return status;
            }
        }
    }
    return core::Status::success();
}

// Rewrites the complete document. Runs inside the caller's transaction. Order:
// pools, scripts/saved queries (parents of query tables), sheets, objects with
// their specialisations and content, then metadata.
core::Status writeAll(SqliteConnection& db, const core::DocumentModel& model)
{
    const std::int64_t now = core::nowUnixMs();
    if (const core::Status status = writePools(db, model); !status.ok) {
        return status;
    }
    if (const core::Status status = syncCustomFunctions(db, model.customFunctions()); !status.ok) {
        return status;
    }
    if (const core::Status status = syncSqlQueries(db, model.sqlQueries()); !status.ok) {
        return status;
    }
    for (const core::Sheet& sheet : model.sheets()) {
        if (const core::Status status = upsertSheet(db, sheet); !status.ok) {
            return status;
        }
        for (const auto& object : sheet.objects) {
            if (const core::Status status = upsertObject(db, *object); !status.ok) {
                return status;
            }
            switch (object->type()) {
            case core::ObjectType::Table: {
                const auto* table = static_cast<const core::Table*>(object.get());
                if (const core::Status status = upsertTableRow(db, *table); !status.ok) {
                    return status;
                }
                if (const core::Status status = writeTableContent(db, *table, now); !status.ok) {
                    return status;
                }
                if (const core::Status status = rewriteConditionalRules(db, table->id(),
                        table->conditionalRulesJson); !status.ok) {
                    return status;
                }
                break;
            }
            case core::ObjectType::QueryTable: {
                const auto* table = static_cast<const core::QueryTable*>(object.get());
                if (const core::Status status = upsertQueryTable(db, *table); !status.ok) {
                    return status;
                }
                break;
            }
            case core::ObjectType::Chart: {
                const auto* chart = static_cast<const core::Chart*>(object.get());
                if (const core::Status status = upsertChart(db, *chart); !status.ok) {
                    return status;
                }
                break;
            }
            case core::ObjectType::TextBox:
            case core::ObjectType::Shape:
            case core::ObjectType::Image:
                break; // fully stored in canvas_objects.payload_json
            }
        }
    }
    return writeMeta(db, model);
}

core::Status deleteAll(SqliteConnection& db)
{
    return db.exec(
        "DELETE FROM cells;"
        "DELETE FROM header_cells;"
        "DELETE FROM merged_ranges;"
        "DELETE FROM conditional_rules;"
        "DELETE FROM table_rows;"
        "DELETE FROM table_cols;"
        "DELETE FROM tables;"
        "DELETE FROM charts;"
        "DELETE FROM query_tables;"
        "DELETE FROM canvas_objects;"
        "DELETE FROM sheets;"
        "DELETE FROM cell_styles;"
        "DELETE FROM cell_formats;"
        "DELETE FROM custom_functions;"
        "DELETE FROM sql_queries;"
        "DELETE FROM document_meta;");
}

// ---- incremental writes (persist) ---------------------------------------------------------------

// What one persist() transaction has to write, coalesced from the events.
struct TablePlan {
    std::unordered_set<EntityId> rowsToWrite;
    std::unordered_set<EntityId> colsToWrite;
    std::unordered_set<EntityId> rowsToRemove;
    std::unordered_set<EntityId> colsToRemove;
    std::vector<CellKey> cells;
    std::unordered_set<CellKey, core::CellKey::Hash> cellsSeen;
    bool tableRowChanged = false;     // upsert the tables row
    bool conditionalsChanged = false; // rewrite conditional_rules
    bool mergedChanged = false;       // rewrite merged_ranges
    bool fullStructure = false;       // ObjectAdded: content written with the object
};

struct WritePlan {
    std::unordered_set<std::int32_t> styleIds;
    std::unordered_set<std::int32_t> formatIds;
    bool functionsChanged = false;
    bool queriesChanged = false;
    bool allSheets = false;
    std::unordered_set<EntityId> sheetsToWrite;
    std::unordered_set<EntityId> sheetsToRemove;
    std::unordered_set<EntityId> objectsToWrite;
    std::unordered_set<EntityId> objectsToRemove;
    std::unordered_map<EntityId, TablePlan> tables;
    std::unordered_set<std::string> metaKeys;
    bool reload = false;
};

TablePlan& tablePlanFor(WritePlan& plan, EntityId tableId)
{
    return plan.tables.try_emplace(tableId).first->second;
}

WritePlan buildPlan(const core::DocumentModel& model, const std::vector<DocumentChangeEvent>& events)
{
    WritePlan plan;
    for (const DocumentChangeEvent& event : events) {
        switch (event.kind) {
        case DocumentChangeEvent::Kind::CellsChanged: {
            TablePlan& table = tablePlanFor(plan, event.objectId);
            for (const CellKey& key : event.cells) {
                if (table.cellsSeen.insert(key).second) {
                    table.cells.push_back(key);
                }
            }
            break;
        }
        case DocumentChangeEvent::Kind::RowsChanged: {
            TablePlan& table = tablePlanFor(plan, event.objectId);
            table.rowsToWrite.insert(event.rowIds.begin(), event.rowIds.end());
            break;
        }
        case DocumentChangeEvent::Kind::RowsRemoved: {
            TablePlan& table = tablePlanFor(plan, event.objectId);
            table.rowsToRemove.insert(event.rowIds.begin(), event.rowIds.end());
            break;
        }
        case DocumentChangeEvent::Kind::ColsChanged: {
            TablePlan& table = tablePlanFor(plan, event.objectId);
            table.colsToWrite.insert(event.colIds.begin(), event.colIds.end());
            break;
        }
        case DocumentChangeEvent::Kind::ColsRemoved: {
            TablePlan& table = tablePlanFor(plan, event.objectId);
            table.colsToRemove.insert(event.colIds.begin(), event.colIds.end());
            break;
        }
        case DocumentChangeEvent::Kind::TableOptionsChanged: {
            TablePlan& table = tablePlanFor(plan, event.objectId);
            table.tableRowChanged = true;
            table.conditionalsChanged = true;
            break;
        }
        case DocumentChangeEvent::Kind::MergedRangesChanged: {
            tablePlanFor(plan, event.objectId).mergedChanged = true;
            break;
        }
        case DocumentChangeEvent::Kind::ObjectAdded: {
            plan.objectsToWrite.insert(event.objectId);
            // A fresh table object carries its whole content.
            if (model.tableById(event.objectId) != nullptr) {
                TablePlan& table = tablePlanFor(plan, event.objectId);
                table.fullStructure = true;
                table.tableRowChanged = true;
            }
            break;
        }
        case DocumentChangeEvent::Kind::ObjectChanged: {
            plan.objectsToWrite.insert(event.objectId);
            if (model.tableById(event.objectId) != nullptr) {
                // Theme or sort/filter rules may have changed with the object.
                tablePlanFor(plan, event.objectId).tableRowChanged = true;
            }
            break;
        }
        case DocumentChangeEvent::Kind::ObjectRemoved:
            plan.objectsToRemove.insert(event.objectId);
            break;
        case DocumentChangeEvent::Kind::SheetAdded:
        case DocumentChangeEvent::Kind::SheetChanged:
        case DocumentChangeEvent::Kind::SheetViewChanged:
            plan.sheetsToWrite.insert(event.sheetId);
            break;
        case DocumentChangeEvent::Kind::SheetsReordered:
            plan.allSheets = true;
            break;
        case DocumentChangeEvent::Kind::SheetRemoved:
            plan.sheetsToRemove.insert(event.sheetId);
            break;
        case DocumentChangeEvent::Kind::StylesChanged:
            plan.styleIds.insert(event.poolIds.begin(), event.poolIds.end());
            break;
        case DocumentChangeEvent::Kind::FormatsChanged:
            plan.formatIds.insert(event.poolIds.begin(), event.poolIds.end());
            break;
        case DocumentChangeEvent::Kind::CustomFunctionsChanged:
            plan.functionsChanged = true;
            break;
        case DocumentChangeEvent::Kind::SqlQueriesChanged:
            plan.queriesChanged = true;
            break;
        case DocumentChangeEvent::Kind::MetaChanged:
            plan.metaKeys.insert(event.text);
            break;
        case DocumentChangeEvent::Kind::DocumentReloaded:
            plan.reload = true;
            break;
        }
    }
    return plan;
}

// Applies the coalesced plan. Order: pools, scripts/saved queries, sheets,
// objects, table structures, cells, metadata (parents before children).
core::Status applyPlan(SqliteConnection& db, const core::DocumentModel& model, const WritePlan& plan,
    std::int64_t now)
{
    for (const std::int32_t id : plan.styleIds) {
        if (const core::CellStyle* style = model.styles().find(id)) {
            if (const core::Status status = upsertStyle(db, id, *style); !status.ok) {
                return status;
            }
        }
    }
    for (const std::int32_t id : plan.formatIds) {
        if (const core::CellFormat* format = model.formats().find(id)) {
            if (const core::Status status = upsertFormat(db, id, *format); !status.ok) {
                return status;
            }
        }
    }

    if (plan.functionsChanged) {
        if (const core::Status status = syncCustomFunctions(db, model.customFunctions()); !status.ok) {
            return status;
        }
    }
    if (plan.queriesChanged) {
        if (const core::Status status = syncSqlQueries(db, model.sqlQueries()); !status.ok) {
            return status;
        }
    }

    if (plan.allSheets) {
        for (const core::Sheet& sheet : model.sheets()) {
            if (const core::Status status = upsertSheet(db, sheet); !status.ok) {
                return status;
            }
        }
    } else {
        for (const EntityId id : plan.sheetsToWrite) {
            if (const core::Sheet* sheet = model.sheetById(id)) {
                if (const core::Status status = upsertSheet(db, *sheet); !status.ok) {
                    return status;
                }
            }
        }
    }
    for (const EntityId id : plan.sheetsToRemove) {
        if (const core::Status status = runOnce(db, kSheetDelete, [id](Statement& stmt) {
                stmt.bind(1, static_cast<std::int64_t>(id));
            }); !status.ok) {
            return status;
        }
    }

    static const TablePlan kNoTablePlan;
    for (const EntityId id : plan.objectsToWrite) {
        const core::CanvasObject* object = model.objectById(id);
        if (object == nullptr) {
            continue;
        }
        if (const core::Status status = upsertObject(db, *object); !status.ok) {
            return status;
        }
        const TablePlan& tablePlan = plan.tables.contains(id) ? plan.tables.at(id) : kNoTablePlan;
        switch (object->type()) {
        case core::ObjectType::Table: {
            const auto* table = static_cast<const core::Table*>(object);
            if (tablePlan.fullStructure) {
                // The fresh object carries its whole content; the tables row
                // must exist before the rows and columns that reference it.
                if (const core::Status status = upsertTableRow(db, *table); !status.ok) {
                    return status;
                }
                if (const core::Status status = writeTableContent(db, *table, now); !status.ok) {
                    return status;
                }
                if (const core::Status status = rewriteConditionalRules(db, table->id(),
                        table->conditionalRulesJson); !status.ok) {
                    return status;
                }
            }
            break;
        }
        case core::ObjectType::QueryTable: {
            const auto* table = static_cast<const core::QueryTable*>(object);
            if (const core::Status status = upsertQueryTable(db, *table); !status.ok) {
                return status;
            }
            break;
        }
        case core::ObjectType::Chart: {
            const auto* chart = static_cast<const core::Chart*>(object);
            if (const core::Status status = upsertChart(db, *chart); !status.ok) {
                return status;
            }
            break;
        }
        case core::ObjectType::TextBox:
        case core::ObjectType::Shape:
        case core::ObjectType::Image:
            break;
        }
    }
    for (const EntityId id : plan.objectsToRemove) {
        if (const core::Status status = runOnce(db, kObjectDelete, [id](Statement& stmt) {
                stmt.bind(1, static_cast<std::int64_t>(id));
            }); !status.ok) {
            return status;
        }
    }

    for (const auto& [tableId, tablePlan] : plan.tables) {
        if (tablePlan.fullStructure) {
            continue; // already written with the object
        }
        const core::Table* table = model.tableById(tableId);
        if (table == nullptr) {
            continue; // removed in this batch; the cascade handled its rows
        }
        if (tablePlan.tableRowChanged) {
            if (const core::Status status = upsertTableRow(db, *table); !status.ok) {
                return status;
            }
        }
        if (tablePlan.conditionalsChanged) {
            if (const core::Status status = rewriteConditionalRules(db, tableId,
                    table->conditionalRulesJson); !status.ok) {
                return status;
            }
        }
        if (tablePlan.mergedChanged) {
            if (const core::Status status = rewriteMergedRanges(db, *table); !status.ok) {
                return status;
            }
        }
        if (!tablePlan.rowsToWrite.empty()) {
            // A row that is new to the database also brings its cells.
            std::string error;
            Statement rowStmt = db.prepare(kRowUpsert, &error);
            if (!rowStmt.isValid()) {
                return sqlFailure(kRowUpsert, error);
            }
            Statement cellStmt = db.prepare(kCellUpsert, &error);
            if (!cellStmt.isValid()) {
                return sqlFailure(kCellUpsert, error);
            }
            for (const EntityId rowId : tablePlan.rowsToWrite) {
                if (tablePlan.rowsToRemove.count(rowId) != 0) {
                    continue;
                }
                const int pos = table->rowPos(rowId);
                if (pos < 0) {
                    continue;
                }
                const core::Table::Row& row = table->rows[static_cast<std::size_t>(pos)];
                bindRowRecord(rowStmt, tableId, row);
                if (!rowStmt.step(&error) && !error.empty()) {
                    return sqlFailure(kRowUpsert, error);
                }
                rowStmt.reset();
                for (const auto& [colId, cell] : row.cells) {
                    if (cell.isBlank()) {
                        continue;
                    }
                    bindCell(cellStmt, tableId, rowId, colId, cell, now,
                        table->isComputed(table->rowPos(rowId), table->colPos(colId)));
                    if (!cellStmt.step(&error) && !error.empty()) {
                        return sqlFailure(kCellUpsert, error);
                    }
                    cellStmt.reset();
                }
            }
        }
        if (!tablePlan.colsToWrite.empty()) {
            std::string error;
            Statement colStmt = db.prepare(kColUpsert, &error);
            if (!colStmt.isValid()) {
                return sqlFailure(kColUpsert, error);
            }
            for (const EntityId colId : tablePlan.colsToWrite) {
                if (tablePlan.colsToRemove.count(colId) != 0) {
                    continue;
                }
                const int pos = table->colPos(colId);
                if (pos < 0) {
                    continue;
                }
                const core::Table::Column& column = table->cols[static_cast<std::size_t>(pos)];
                bindColRecord(colStmt, tableId, column);
                if (!colStmt.step(&error) && !error.empty()) {
                    return sqlFailure(kColUpsert, error);
                }
                colStmt.reset();
                // A column new to the database brings its header cell along.
                if (const core::Status status = putHeaderCell(db, *table, colId, column.header, now); !status.ok) {
                    return status;
                }
            }
        }
        if (!tablePlan.rowsToRemove.empty()) {
            std::string error;
            Statement stmt = db.prepare(kRowDelete, &error);
            if (!stmt.isValid()) {
                return sqlFailure(kRowDelete, error);
            }
            for (const EntityId rowId : tablePlan.rowsToRemove) {
                // Cells and merged ranges cascade through foreign keys.
                stmt.bind(1, static_cast<std::int64_t>(rowId));
                if (!stmt.step(&error) && !error.empty()) {
                    return sqlFailure(kRowDelete, error);
                }
                stmt.reset();
            }
        }
        if (!tablePlan.colsToRemove.empty()) {
            std::string error;
            Statement stmt = db.prepare(kColDelete, &error);
            if (!stmt.isValid()) {
                return sqlFailure(kColDelete, error);
            }
            for (const EntityId colId : tablePlan.colsToRemove) {
                stmt.bind(1, static_cast<std::int64_t>(colId));
                if (!stmt.step(&error) && !error.empty()) {
                    return sqlFailure(kColDelete, error);
                }
                stmt.reset();
            }
        }
    }

    if (std::any_of(plan.tables.begin(), plan.tables.end(),
        [](const auto& entry) { return !entry.second.cells.empty(); })) {
        std::string error;
        Statement upsertStmt = db.prepare(kCellUpsert, &error);
        if (!upsertStmt.isValid()) {
            return sqlFailure(kCellUpsert, error);
        }
        Statement deleteStmt = db.prepare(kCellDelete, &error);
        if (!deleteStmt.isValid()) {
            return sqlFailure(kCellDelete, error);
        }
        for (const auto& [tableId, tablePlan] : plan.tables) {
            if (tablePlan.fullStructure) {
                continue; // content written from the model with the object
            }
            for (const CellKey& key : tablePlan.cells) {
                if (tablePlan.rowsToRemove.count(key.rowId) != 0) {
                    continue;
                }
                const core::Table* table = model.tableById(key.tableId);
                if (table != nullptr && table->isHeaderRow(key.rowId)) {
                    // Row 0 is the header: its cell belongs to the column and
                    // is stored apart from the data.
                    if (const core::Table::Column* column = table->column(key.colId); column != nullptr) {
                        if (const core::Status status = putHeaderCell(db, *table, key.colId, column->header, now);
                            !status.ok) {
                            return status;
                        }
                    }
                    continue;
                }
                const core::Cell* cell = table != nullptr ? table->cell(key.rowId, key.colId) : nullptr;
                if (cell != nullptr && !cell->isBlank()) {
                    bindCell(upsertStmt, key.tableId, key.rowId, key.colId, *cell, now,
                        table->isComputed(table->rowPos(key.rowId), table->colPos(key.colId)));
                    if (!upsertStmt.step(&error) && !error.empty()) {
                        return sqlFailure(kCellUpsert, error);
                    }
                    upsertStmt.reset();
                } else {
                    // Blank cells do not exist in the sparse store: drop the row.
                    deleteStmt.bind(1, static_cast<std::int64_t>(key.tableId));
                    deleteStmt.bind(2, static_cast<std::int64_t>(key.rowId));
                    deleteStmt.bind(3, static_cast<std::int64_t>(key.colId));
                    if (!deleteStmt.step(&error) && !error.empty()) {
                        return sqlFailure(kCellDelete, error);
                    }
                    deleteStmt.reset();
                }
            }
        }
    }

    for (const std::string& key : plan.metaKeys) {
        if (const core::Status status = upsertMeta(db, key, model.meta(key)); !status.ok) {
            return status;
        }
    }
    return core::Status::success();
}

// ---- loaders ------------------------------------------------------------------------------------

// Id -> pointer maps built while loading so that rows, columns and cells can
// be placed in O(1) instead of searching their table.
struct LoadContext {
    std::unordered_map<EntityId, core::Table*> tables;
    std::unordered_map<EntityId, core::Table::Row*> rows;
    std::unordered_map<EntityId, core::Table::Column*> cols;
};

core::Status loadStyles(SqliteConnection& db, core::DocumentModel& model)
{
    static constexpr const char* kSql = "SELECT id, style_json FROM cell_styles ORDER BY id";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        const auto id = static_cast<std::int32_t>(stmt.int64(0));
        const auto json = core::Json::parse(stmt.text(1));
        model.adoptStyle(id, core::cellStyleFromJson(json.value_or(core::Json::object())));
    });
}

core::Status loadFormats(SqliteConnection& db, core::DocumentModel& model)
{
    static constexpr const char* kSql = "SELECT id, format_kind, options_json FROM cell_formats ORDER BY id";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        const auto id = static_cast<std::int32_t>(stmt.int64(0));
        core::CellFormat format;
        if (const auto kind = core::parseFormatKind(stmt.text(1))) {
            format.kind = *kind; // the column is authoritative
        }
        const auto options = core::Json::parse(stmt.text(2));
        format.options = core::formatOptionsFromJson(options.value_or(core::Json::object()));
        model.adoptFormat(id, format);
    });
}

core::Status loadSheets(SqliteConnection& db, core::DocumentModel& model)
{
    static constexpr const char* kSql =
        "SELECT id, name, order_key, bg_color, show_grid, zoom, scroll_x, scroll_y, created_at,"
        " updated_at FROM sheets ORDER BY order_key, id";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        core::Sheet& sheet = model.adoptSheet(static_cast<EntityId>(stmt.int64(0)), stmt.text(1));
        sheet.orderKey = stmt.int64(2);
        sheet.bgColor = stmt.text(3);
        sheet.showGrid = stmt.int64(4) != 0;
        sheet.zoom = stmt.real(5);
        sheet.scrollX = stmt.real(6);
        sheet.scrollY = stmt.real(7);
        sheet.createdAt = stmt.int64(8);
        sheet.updatedAt = stmt.int64(9);
    });
}

core::Status loadObjects(SqliteConnection& db, core::DocumentModel& model, LoadContext& context)
{
    static constexpr const char* kSql =
        "SELECT id, sheet_id, obj_type, name, x, y, width, height, rotation, z_index, locked,"
        " visible, payload_json FROM canvas_objects ORDER BY sheet_id, z_index, id";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        const auto type = core::parseObjectType(stmt.text(2));
        if (!type) {
            return; // written by a newer build: keep the rest of the document
        }
        const EntityId id = static_cast<EntityId>(stmt.int64(0));
        const EntityId sheetId = static_cast<EntityId>(stmt.int64(1));
        const std::string name = stmt.text(3);

        std::unique_ptr<core::CanvasObject> object;
        switch (*type) {
        case core::ObjectType::Table: object = std::make_unique<core::Table>(id, sheetId, name); break;
        case core::ObjectType::QueryTable: object = std::make_unique<core::QueryTable>(id, sheetId, name); break;
        case core::ObjectType::Chart: object = std::make_unique<core::Chart>(id, sheetId, name); break;
        case core::ObjectType::TextBox: object = std::make_unique<core::TextBox>(id, sheetId, name); break;
        case core::ObjectType::Shape: object = std::make_unique<core::Shape>(id, sheetId, name); break;
        case core::ObjectType::Image: object = std::make_unique<core::Image>(id, sheetId, name); break;
        }
        object->setBounds(core::Rect{stmt.real(4), stmt.real(5), stmt.real(6), stmt.real(7)});
        object->setRotation(stmt.real(8));
        object->setLocked(stmt.int64(10) != 0);
        object->setVisible(stmt.int64(11) != 0);
        if (const auto payload = core::Json::parse(stmt.text(12))) {
            object->setPayload(*payload);
        }
        // Ascending z_index per sheet: attachObject renumbers z, so the attach
        // order becomes the final z-order of the sheet.
        core::CanvasObject& attached = model.adoptObject(std::move(object));
        if (auto* table = dynamic_cast<core::Table*>(&attached)) {
            context.tables.emplace(attached.id(), table);
        }
    });
}

core::Status loadTableOptions(SqliteConnection& db, LoadContext& context)
{
    static constexpr const char* kSql =
        "SELECT object_id, footer_rows, freeze_header_rows, show_title, alternating_rows, default_row_height,"
        " default_col_width, theme_json, sort_rules_json, filter_rules_json FROM tables";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        const auto it = context.tables.find(static_cast<EntityId>(stmt.int64(0)));
        if (it == context.tables.end()) {
            return;
        }
        core::Table& table = *it->second;
        table.options.footerRows = static_cast<int>(stmt.int64(1));
        table.options.freezeHeaderRows = stmt.int64(2) != 0;
        table.options.showTitle = stmt.int64(3) != 0;
        table.options.alternatingRows = stmt.int64(4) != 0;
        table.options.defaultRowHeight = stmt.real(5);
        table.options.defaultColWidth = stmt.real(6);
        const auto theme = core::Json::parse(stmt.text(7));
        table.options.theme = core::tableThemeFromJson(theme.value_or(core::Json::object()));
        table.sortRulesJson = stmt.text(8);
        table.filterRulesJson = stmt.text(9);
    });
}

core::Status loadTableRows(SqliteConnection& db, core::DocumentModel& model, LoadContext& context)
{
    static constexpr const char* kSql =
        "SELECT id, table_id, order_key, height, hidden, filtered_out, default_style_id FROM table_rows"
        " ORDER BY table_id, order_key, id";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        const auto it = context.tables.find(static_cast<EntityId>(stmt.int64(1)));
        if (it == context.tables.end()) {
            return;
        }
        core::Table& table = *it->second;
        const EntityId id = static_cast<EntityId>(stmt.int64(0));
        model.reserveId(id);
        core::Table::Row& row = table.appendRow(id, stmt.int64(2), stmt.real(3));
        row.hidden = stmt.int64(4) != 0;
        row.filteredOut = stmt.int64(5) != 0;
        row.styleId = stmt.isNull(6) ? 0 : static_cast<std::int32_t>(stmt.int64(6));
    });
}

// Indexes every appended row/column once the axes are complete: pointers into
// a growing vector would dangle on reallocation, so the maps must be built
// after loadTableRows/loadTableCols finished all appends.
void indexTableAxes(LoadContext& context)
{
    for (auto& [id, table] : context.tables) {
        for (core::Table::Row& row : table->rows) {
            context.rows.emplace(row.id, &row);
        }
        for (core::Table::Column& column : table->cols) {
            context.cols.emplace(column.id, &column);
        }
    }
}

core::Status loadTableCols(SqliteConnection& db, core::DocumentModel& model, LoadContext& context)
{
    static constexpr const char* kSql =
        "SELECT id, table_id, order_key, width, hidden, default_style_id, formula_source, formula_ir_json"
        " FROM table_cols ORDER BY table_id, order_key, id";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        const auto it = context.tables.find(static_cast<EntityId>(stmt.int64(1)));
        if (it == context.tables.end()) {
            return;
        }
        core::Table& table = *it->second;
        const EntityId id = static_cast<EntityId>(stmt.int64(0));
        model.reserveId(id);
        core::Table::Column& column = table.appendColumn(id, stmt.int64(2), stmt.real(3));
        column.hidden = stmt.int64(4) != 0;
        column.styleId = stmt.isNull(5) ? 0 : static_cast<std::int32_t>(stmt.int64(5));
        column.formulaSource = stmt.text(6);
        column.formulaIr = stmt.text(7);
    });
}

core::Status loadCells(SqliteConnection& db, core::DocumentModel& model, LoadContext& context)
{
    static constexpr const char* kSql =
        "SELECT table_id, row_id, col_id, value_type, num_value, raw_text,"
        " cached_type, cached_num, cached_text, error_code, error_message,"
        " style_id, format_id, control_json FROM cells";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        const EntityId rowId = static_cast<EntityId>(stmt.int64(cRowId));
        const EntityId colId = static_cast<EntityId>(stmt.int64(cColId));
        const auto rowIt = context.rows.find(rowId);
        const auto colIt = context.cols.find(colId);
        if (rowIt == context.rows.end() || colIt == context.cols.end()) {
            return;
        }
        model.reserveId(rowId);
        model.reserveId(colId);
        core::Cell& cell = rowIt->second->cells[colId];
        fillCell(stmt, cell);
        if (cell.isBlank()) {
            rowIt->second->cells.erase(colId); // keep the in-memory store sparse
        }
    });
}

// The header row's cells, one per column, into the columns that own them.
core::Status loadHeaderCells(SqliteConnection& db, core::DocumentModel& model, LoadContext& context)
{
    static constexpr const char* kSql =
        "SELECT table_id, col_id, value_type, num_value, raw_text, error_code, error_message,"
        " style_id, format_id, control_json FROM header_cells";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        const EntityId colId = static_cast<EntityId>(stmt.int64(hColId));
        const auto colIt = context.cols.find(colId);
        if (colIt == context.cols.end()) {
            return;
        }
        model.reserveId(colId);
        core::Cell& cell = colIt->second->header;
        fillHeaderCell(stmt, cell);
        if (cell.isBlank()) {
            cell = core::Cell{}; // keep the in-memory store sparse
        }
    });
}

core::Status loadMergedRanges(SqliteConnection& db, core::DocumentModel& model, LoadContext& context)
{
    static constexpr const char* kSql =
        "SELECT id, table_id, start_row_id, start_col_id, end_row_id, end_col_id FROM merged_ranges"
        " ORDER BY table_id, id";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        const auto it = context.tables.find(static_cast<EntityId>(stmt.int64(1)));
        if (it == context.tables.end()) {
            return;
        }
        core::MergedRange range;
        range.id = static_cast<EntityId>(stmt.int64(0));
        range.startRowId = static_cast<EntityId>(stmt.int64(2));
        range.startColId = static_cast<EntityId>(stmt.int64(3));
        range.endRowId = static_cast<EntityId>(stmt.int64(4));
        range.endColId = static_cast<EntityId>(stmt.int64(5));
        model.reserveId(range.id);
        it->second->mergedRanges.push_back(range);
    });
}

core::Status loadConditionalRules(SqliteConnection& db, core::DocumentModel& model, LoadContext& context)
{
    static constexpr const char* kSql =
        "SELECT id, table_id, scope_json, priority, rule_kind, rule_expr, style_id, enabled"
        " FROM conditional_rules ORDER BY table_id, priority, id";
    std::unordered_map<EntityId, core::Json> rulesByTable;
    if (const core::Status status = queryRows(db, kSql, [&](const Statement& stmt) {
            const EntityId tableId = static_cast<EntityId>(stmt.int64(1));
            core::Json rule = core::Json::object();
            rule["id"] = static_cast<std::int64_t>(stmt.int64(0));
            const auto scope = core::Json::parse(stmt.text(2));
            rule["scope"] = scope.value_or(core::Json::object()); // stored verbatim
            rule["priority"] = stmt.int64(3);
            rule["kind"] = stmt.text(4);
            rule["expr"] = stmt.text(5);
            rule["styleId"] = static_cast<std::int64_t>(stmt.int64(6));
            rule["enabled"] = stmt.int64(7) != 0;
            model.reserveId(static_cast<EntityId>(stmt.int64(0)));
            rulesByTable.try_emplace(tableId, core::Json::array()).first->second.push_back(std::move(rule));
        }); !status.ok) {
        return status;
    }
    for (const auto& [tableId, rules] : rulesByTable) {
        const auto it = context.tables.find(tableId);
        if (it != context.tables.end()) {
            it->second->conditionalRulesJson = rules.dump();
        }
    }
    return core::Status::success();
}

core::Status loadCharts(SqliteConnection& db, core::DocumentModel& model)
{
    static constexpr const char* kSql =
        "SELECT object_id, chart_type, title, source_spec_json, config_json FROM charts ORDER BY object_id";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        auto* chart = model.objectById<core::Chart>(static_cast<EntityId>(stmt.int64(0)));
        if (chart == nullptr) {
            return;
        }
        chart->chartType = stmt.text(1);
        chart->title = stmt.text(2);
        chart->sourceSpecJson = stmt.text(3);
        chart->configJson = stmt.text(4);
    });
}

core::Status loadQueryTables(SqliteConnection& db, core::DocumentModel& model)
{
    static constexpr const char* kSql =
        "SELECT object_id, query_id, sql_text, auto_refresh, show_title, alternating_rows,"
        " column_formats_json, theme_json, cached_result_json, last_error, last_run_at FROM query_tables"
        " ORDER BY object_id";
    return queryRows(db, kSql, [&](const Statement& stmt) {
        auto* table = model.objectById<core::QueryTable>(static_cast<EntityId>(stmt.int64(0)));
        if (table == nullptr) {
            return;
        }
        table->queryId = stmt.isNull(1) ? kInvalidId : static_cast<EntityId>(stmt.int64(1));
        table->sqlText = stmt.text(2);
        table->autoRefresh = stmt.int64(3) != 0;
        table->showTitle = stmt.int64(4) != 0;
        table->alternatingRows = stmt.int64(5) != 0;
        table->columnFormatsJson = stmt.text(6);
        table->themeJson = stmt.text(7);
        const auto cached = core::Json::parse(stmt.text(8));
        table->setResult(core::QueryResult::fromJson(cached.value_or(core::Json::object())));
        table->lastError = stmt.isNull(9) ? std::string() : stmt.text(9);
        table->lastRunAt = stmt.int64(10);
        // Derived caches are rebuilt directly: the model's setQueryResult would
        // record an event and stamp a new lastRunAt.
        table->refreshColumnCache(model.formats());
        table->syncBounds();
    });
}

core::Status loadCustomFunctions(SqliteConnection& db, core::DocumentModel& model)
{
    static constexpr const char* kSql =
        "SELECT id, name, code, description, enabled, updated_at FROM custom_functions ORDER BY id";
    std::vector<core::CustomFunction> functions;
    if (const core::Status status = queryRows(db, kSql, [&](const Statement& stmt) {
            core::CustomFunction function;
            function.id = stmt.int64(0);
            function.name = stmt.text(1);
            function.code = stmt.text(2);
            function.description = stmt.text(3);
            function.enabled = stmt.int64(4) != 0;
            function.updatedAt = stmt.int64(5);
            model.reserveId(static_cast<EntityId>(function.id));
            functions.push_back(std::move(function));
        }); !status.ok) {
        return status;
    }
    model.setCustomFunctions(std::move(functions));
    return core::Status::success();
}

core::Status loadSqlQueries(SqliteConnection& db, core::DocumentModel& model)
{
    static constexpr const char* kSql =
        "SELECT id, name, sql_text, description, auto_refresh, updated_at FROM sql_queries ORDER BY id";
    std::vector<core::SavedSqlQuery> queries;
    if (const core::Status status = queryRows(db, kSql, [&](const Statement& stmt) {
            core::SavedSqlQuery query;
            query.id = stmt.int64(0);
            query.name = stmt.text(1);
            query.sqlText = stmt.text(2);
            query.description = stmt.text(3);
            query.autoRefresh = stmt.int64(4) != 0;
            query.updatedAt = stmt.int64(5);
            model.reserveId(static_cast<EntityId>(query.id));
            queries.push_back(std::move(query));
        }); !status.ok) {
        return status;
    }
    model.setSqlQueries(std::move(queries));
    return core::Status::success();
}

core::Status loadMeta(SqliteConnection& db, core::DocumentModel& model)
{
    static constexpr const char* kSql = "SELECT key, value FROM document_meta";
    return queryRows(db, kSql, [&](const Statement& stmt) { model.setMeta(stmt.text(0), stmt.text(1)); });
}

core::Status loadAll(SqliteConnection& db, core::DocumentModel& model, LoadContext& context)
{
    if (const core::Status status = loadStyles(db, model); !status.ok) {
        return status;
    }
    if (const core::Status status = loadFormats(db, model); !status.ok) {
        return status;
    }
    if (const core::Status status = loadSheets(db, model); !status.ok) {
        return status;
    }
    if (const core::Status status = loadObjects(db, model, context); !status.ok) {
        return status;
    }
    if (const core::Status status = loadTableOptions(db, context); !status.ok) {
        return status;
    }
    if (const core::Status status = loadTableRows(db, model, context); !status.ok) {
        return status;
    }
    if (const core::Status status = loadTableCols(db, model, context); !status.ok) {
        return status;
    }
    indexTableAxes(context);
    if (const core::Status status = loadCells(db, model, context); !status.ok) {
        return status;
    }
    if (const core::Status status = loadHeaderCells(db, model, context); !status.ok) {
        return status;
    }
    if (const core::Status status = loadMergedRanges(db, model, context); !status.ok) {
        return status;
    }
    if (const core::Status status = loadConditionalRules(db, model, context); !status.ok) {
        return status;
    }
    if (const core::Status status = loadCharts(db, model); !status.ok) {
        return status;
    }
    if (const core::Status status = loadQueryTables(db, model); !status.ok) {
        return status;
    }
    if (const core::Status status = loadCustomFunctions(db, model); !status.ok) {
        return status;
    }
    if (const core::Status status = loadSqlQueries(db, model); !status.ok) {
        return status;
    }
    if (const core::Status status = loadMeta(db, model); !status.ok) {
        return status;
    }
    // attachObject recomputed bounds before the grid content existed.
    for (auto& [id, table] : context.tables) {
        table->syncBounds();
    }
    return core::Status::success();
}

} // namespace

// ---- SqliteDocumentRepository -------------------------------------------------------------------

SqliteDocumentRepository::~SqliteDocumentRepository()
{
    close();
}

core::Status SqliteDocumentRepository::create(const std::filesystem::path& path,
    const core::DocumentModel& model)
{
    close();
    // A fresh start also removes stale companions of a previous document.
    std::error_code ignored;
    const std::string base = path.string();
    std::filesystem::remove(path, ignored);
    std::filesystem::remove(base + "-wal", ignored);
    std::filesystem::remove(base + "-shm", ignored);
    std::filesystem::remove(base + "-journal", ignored);

    if (const core::Status status = db_.open(path, SqliteConnection::OpenMode::ReadWriteCreate); !status.ok) {
        return status;
    }
    if (const core::Status status = SchemaMigrator::initialize(db_); !status.ok) {
        db_.close();
        return status;
    }
    path_ = path;
    Transaction transaction(db_);
    if (const core::Status status = writeAll(db_, model); !status.ok) {
        return status;
    }
    return transaction.commit();
}

core::Status SqliteDocumentRepository::open(const std::filesystem::path& path, core::DocumentModel& model,
    std::string* log)
{
    close();
    if (const core::Status status = db_.open(path, SqliteConnection::OpenMode::ReadWrite); !status.ok) {
        return status;
    }
    if (const core::Status status = SchemaMigrator::prepare(db_, path.string(), log); !status.ok) {
        db_.close();
        return status;
    }
    path_ = path;

    // The loader drives the model directly; a throw-away sink swallows the
    // adoption events so the real observer only learns about the finished
    // document through the single DocumentReloaded below.
    core::DocumentChangeEventSink* sink = model.eventSink();
    core::DocumentChangeEventCollector throwaway;
    model.setEventSink(&throwaway);
    model.clearAll();
    LoadContext context;
    const core::Status status = loadAll(db_, model, context);
    model.setEventSink(sink);
    if (!status.ok) {
        model.clearAll(); // never leave a half-loaded document behind
        db_.close();
        path_.clear();
        return status;
    }
    model.note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::DocumentReloaded));
    return core::Status::success();
}

core::Status SqliteDocumentRepository::saveAll(const core::DocumentModel& model)
{
    if (!db_.isOpen()) {
        return core::Status::failure("saveAll", "document is not open");
    }
    Transaction transaction(db_);
    if (const core::Status status = deleteAll(db_); !status.ok) {
        return status;
    }
    if (const core::Status status = writeAll(db_, model); !status.ok) {
        return status;
    }
    return transaction.commit();
}

core::Status SqliteDocumentRepository::persist(const core::DocumentModel& model,
    const std::vector<DocumentChangeEvent>& events)
{
    if (!db_.isOpen()) {
        return core::Status::failure("persist", "document is not open");
    }
    if (events.empty()) {
        return core::Status::success();
    }
    Transaction transaction(db_);
    const WritePlan plan = buildPlan(model, events);
    core::Status status;
    if (plan.reload) {
        // A reload replaced the whole document; the full rewrite supersedes
        // every other event in the batch.
        status = deleteAll(db_);
        if (status.ok) {
            status = writeAll(db_, model);
        }
    } else {
        status = applyPlan(db_, model, plan, core::nowUnixMs());
    }
    if (!status.ok) {
        return status;
    }
    // One updated_at bump per transaction, whatever the events were.
    if (const core::Status bump = upsertMeta(db_, "updated_at",
        core::formatIsoTimestamp(core::nowUnixMs())); !bump.ok) {
        return bump;
    }
    return transaction.commit();
}

core::Status SqliteDocumentRepository::close()
{
    if (db_.isOpen()) {
        // Best effort: a busy checkpoint still leaves a valid database, and a
        // normal close must succeed regardless.
        (void)db_.walCheckpointTruncate();
        db_.close();
    }
    path_.clear();
    return core::Status::success();
}

core::Status SqliteDocumentRepository::checkpointPassive()
{
    if (!db_.isOpen()) {
        return core::Status::failure("checkpointPassive", "document is not open");
    }
    return db_.walCheckpointPassive();
}

core::Status SqliteDocumentRepository::vacuumInto(const std::filesystem::path& target) const
{
    if (!db_.isOpen()) {
        return core::Status::failure("vacuumInto", "document is not open");
    }
    if (db_.inTransaction()) {
        return core::Status::failure("vacuumInto", "cannot run inside a transaction");
    }
    std::error_code ignored;
    if (std::filesystem::exists(target, ignored)) {
        return core::Status::failure("vacuumInto", "target file already exists");
    }
    return runOnce(db_, "VACUUM INTO ?1",
        [&target](Statement& stmt) { stmt.bind(1, target.string()); });
}

core::Status SqliteDocumentRepository::collectPoolGarbage(const core::DocumentModel& model,
    std::size_t& removedStyles, std::size_t& removedFormats)
{
    removedStyles = 0;
    removedFormats = 0;
    if (!db_.isOpen()) {
        return core::Status::failure("collectPoolGarbage", "document is not open");
    }

    // Every id the database still references, from either pool.
    std::unordered_set<std::int64_t> usedStyles;
    std::unordered_set<std::int64_t> usedFormats;
    static constexpr const char* kStyleRefs =
        "SELECT style_id FROM cells WHERE style_id IS NOT NULL"
        " UNION ALL SELECT style_id FROM header_cells WHERE style_id IS NOT NULL"
        " UNION ALL SELECT default_style_id FROM table_rows WHERE default_style_id IS NOT NULL"
        " UNION ALL SELECT default_style_id FROM table_cols WHERE default_style_id IS NOT NULL"
        " UNION ALL SELECT style_id FROM conditional_rules";
    if (const core::Status status = queryRows(db_, kStyleRefs,
        [&](const Statement& stmt) { usedStyles.insert(stmt.int64(0)); }); !status.ok) {
        return status;
    }
    static constexpr const char* kFormatRefs =
        "SELECT format_id FROM cells WHERE format_id IS NOT NULL"
        " UNION ALL SELECT format_id FROM header_cells WHERE format_id IS NOT NULL";
    if (const core::Status status = queryRows(db_, kFormatRefs,
        [&](const Statement& stmt) { usedFormats.insert(stmt.int64(0)); }); !status.ok) {
        return status;
    }

    // References held by the model that may not be persisted yet: dropping
    // those rows would break the next persist().
    for (const core::Sheet& sheet : model.sheets()) {
        for (const auto& object : sheet.objects) {
            if (const auto* table = dynamic_cast<const core::Table*>(object.get())) {
                for (const core::Table::Row& row : table->rows) {
                    if (row.styleId > 0) {
                        usedStyles.insert(row.styleId);
                    }
                    for (const auto& [colId, cell] : row.cells) {
                        if (cell.styleId > 0) {
                            usedStyles.insert(cell.styleId);
                        }
                        if (cell.formatId > 0) {
                            usedFormats.insert(cell.formatId);
                        }
                    }
                }
                for (const core::Table::Column& column : table->cols) {
                    if (column.styleId > 0) {
                        usedStyles.insert(column.styleId);
                    }
                    if (column.header.styleId > 0) {
                        usedStyles.insert(column.header.styleId);
                    }
                    if (column.header.formatId > 0) {
                        usedFormats.insert(column.header.formatId);
                    }
                }
                for (const ConditionalRuleRow& rule : parseConditionalRules(table->conditionalRulesJson)) {
                    usedStyles.insert(rule.styleId);
                }
            } else if (const auto* queryTable = dynamic_cast<const core::QueryTable*>(object.get())) {
                for (const std::int32_t formatId : queryTable->formatIds) {
                    if (formatId > 0) {
                        usedFormats.insert(formatId);
                    }
                }
            }
        }
    }

    std::vector<std::int64_t> staleStyles;
    std::vector<std::int64_t> staleFormats;
    if (const core::Status status = queryRows(db_, "SELECT id FROM cell_styles", [&](const Statement& stmt) {
            const std::int64_t id = stmt.int64(0);
            if (usedStyles.find(id) == usedStyles.end()) {
                staleStyles.push_back(id);
            }
        }); !status.ok) {
        return status;
    }
    if (const core::Status status = queryRows(db_, "SELECT id FROM cell_formats", [&](const Statement& stmt) {
            const std::int64_t id = stmt.int64(0);
            if (usedFormats.find(id) == usedFormats.end()) {
                staleFormats.push_back(id);
            }
        }); !status.ok) {
        return status;
    }
    if (const core::Status status = deleteIds(db_, "cell_styles", staleStyles, removedStyles); !status.ok) {
        return status;
    }
    return deleteIds(db_, "cell_formats", staleFormats, removedFormats);
}

} // namespace ousia::storage
