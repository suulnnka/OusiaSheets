#include "ui/services/Clipboard.h"

#include "ui/services/GroupCommand.h"

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "app/commands/ObjectCopy.h"
#include "core/model/QueryTable.h"
#include "core/model/Style.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"
#include "core/types/ErrorCode.h"
#include "core/value/InputParser.h"
#include "formula/FormulaEngine.h"
#include "formula/transpiler/FormulaCompiler.h"
#include "formula/transpiler/FormulaIr.h"
#include "ui/TableGraphicsItem.h"

#include <QClipboard>
#include <QMimeData>
#include <QString>
#include <QVariant>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ousia::ui {
namespace {

// The clipboard format names of the internal rich formats (PRD section 4.3).
constexpr const char* kCellsMime = "application/x-ousia-cells";
constexpr const char* kObjectsMime = "application/x-ousia-objects";

// The frozen header declares no data members, so the service's state lives in
// a file-local table keyed by the instance — the same pattern
// DocumentSession.cpp uses for the media of untitled documents. The entry is
// dropped when the QObject is destroyed.
struct ServiceData {
    app::DocumentSession* session = nullptr;
    QClipboard* clipboard = nullptr;
    // Deep copies of the copied objects; a paste clones them again.
    std::vector<std::unique_ptr<core::CanvasObject>> objectClones;
};

std::unordered_map<const ClipboardService*, ServiceData>& serviceData()
{
    static std::unordered_map<const ClipboardService*, ServiceData> data;
    return data;
}

ServiceData& data(const ClipboardService* self)
{
    return serviceData()[self];
}

// ---- value JSON -----------------------------------------------------------------------------
// core::CellValue has no JSON form of its own (only file-local helpers inside
// the model), so the clipboard stores it tagged: numbers, text, booleans, the
// date and duration millisecond payloads, raw JSON text and error codes
// round-trip.

core::Json cellValueToJson(const core::CellValue& value)
{
    switch (value.type()) {
    case core::CellValueType::Empty:
    case core::CellValueType::Computed:
        return core::Json(nullptr);
    case core::CellValueType::Number:
    case core::CellValueType::DateTime: {
        core::Json json = core::Json::object();
        json["t"] = value.type() == core::CellValueType::Number ? "n" : "d";
        json["v"] = value.number(); // DateTime as milliseconds since the epoch
        return json;
    }
    case core::CellValueType::String: {
        core::Json json = core::Json::object();
        json["t"] = "s";
        json["v"] = value.text();
        return json;
    }
    case core::CellValueType::Boolean: {
        core::Json json = core::Json::object();
        json["t"] = "b";
        json["v"] = value.boolean();
        return json;
    }
    case core::CellValueType::Duration: {
        core::Json json = core::Json::object();
        json["t"] = "u";
        json["v"] = value.number(); // milliseconds
        return json;
    }
    case core::CellValueType::Json: {
        core::Json json = core::Json::object();
        json["t"] = "j";
        json["v"] = value.text();
        return json;
    }
    case core::CellValueType::Error: {
        core::Json json = core::Json::object();
        json["t"] = "e";
        json["code"] = static_cast<int>(value.errorCode());
        json["message"] = value.errorMessage();
        return json;
    }
    }
    return core::Json(nullptr);
}

core::CellValue cellValueFromJson(const core::Json& json)
{
    if (!json.isObject()) {
        return core::CellValue{};
    }
    const std::string kind = json["t"].toString();
    if (kind == "n") {
        return core::CellValue::number(json["v"].toDouble());
    }
    if (kind == "s") {
        return core::CellValue::text(json["v"].toString());
    }
    if (kind == "b") {
        return core::CellValue::boolean(json["v"].toBool());
    }
    if (kind == "d") {
        return core::CellValue::dateTimeMs(json["v"].toDouble());
    }
    if (kind == "u") {
        return core::CellValue::durationMs(json["v"].toDouble());
    }
    if (kind == "j") {
        return core::CellValue::json(json["v"].toString());
    }
    if (kind == "e") {
        return core::CellValue::error(static_cast<core::ErrorCode>(json["code"].toInt()), json["message"].toString());
    }
    return core::CellValue{};
}

// ---- text -----------------------------------------------------------------------------------

void appendEscaped(std::string& out, std::string_view text)
{
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '\n': out += "<br>"; break;
        default: out.push_back(c); break;
        }
    }
}

QString htmlOf(const std::vector<std::vector<QString>>& display)
{
    std::string html = "<table>";
    for (const auto& row : display) {
        html += "<tr>";
        for (const QString& field : row) {
            html += "<td>";
            appendEscaped(html, field.toStdString());
            html += "</td>";
        }
        html += "</tr>";
    }
    html += "</table>";
    return QString::fromStdString(html);
}

std::string tsvOf(const std::vector<std::vector<QString>>& display)
{
    std::string text;
    bool firstRow = true;
    for (const auto& row : display) {
        if (!firstRow) {
            text.push_back('\n');
        }
        firstRow = false;
        bool firstField = true;
        for (const QString& field : row) {
            if (!firstField) {
                text.push_back('\t');
            }
            firstField = false;
            text += field.toStdString();
        }
    }
    return text;
}

// ---- cell lookups ---------------------------------------------------------------------------

// The stored cell at a visual position of an editable table; null when the
// store does not hold one (the table is sparse).
const core::Cell* storedCell(const core::Table& table, int row, int col)
{
    return table.cell(table.rowIdAt(row), table.colIdAt(col));
}

// The current format of a target cell, for reading typed input.
core::CellFormat currentFormat(const core::DocumentModel& model, const core::Table& table, const core::CellKey& key)
{
    const core::Cell* existing = table.cell(key.rowId, key.colId);
    const std::int32_t formatId = existing != nullptr ? existing->formatId : 0;
    if (const core::CellFormat* pooled = model.formats().find(formatId)) {
        return *pooled;
    }
    return core::CellFormat{};
}

// Groups the style/format ids of a paste so that cells sharing a pair end in
// one SetCellStylesCommand.
struct StyleBatch {
    std::int32_t styleId = 0;
    std::int32_t formatId = 0;
    std::vector<core::CellKey> keys;
};

void addStyleTarget(std::vector<StyleBatch>& batches, const core::CellKey& key, std::int32_t styleId,
    std::int32_t formatId)
{
    if (styleId == 0 && formatId == 0) {
        return;
    }
    const auto it = std::find_if(batches.begin(), batches.end(),
        [styleId, formatId](const StyleBatch& batch) { return batch.styleId == styleId && batch.formatId == formatId; });
    if (it != batches.end()) {
        it->keys.push_back(key);
    } else {
        batches.push_back(StyleBatch{styleId, formatId, {key}});
    }
}

} // namespace

// ---- the service ----------------------------------------------------------------------------

ClipboardService::ClipboardService(app::DocumentSession& session, QClipboard* clipboard, QObject* parent)
    : QObject(parent)
{
    ServiceData& mine = data(this);
    mine.session = &session;
    mine.clipboard = clipboard;
    connect(this, &QObject::destroyed, [self = this]() { serviceData().erase(self); });
}

bool ClipboardService::hasCells(const QClipboard* clipboard)
{
    return clipboard != nullptr && clipboard->mimeData() != nullptr
        && clipboard->mimeData()->hasFormat(QLatin1String(kCellsMime));
}

bool ClipboardService::hasObjects(const QClipboard* clipboard)
{
    return clipboard != nullptr && clipboard->mimeData() != nullptr
        && clipboard->mimeData()->hasFormat(QLatin1String(kObjectsMime));
}

// ---- cells ----------------------------------------------------------------------------------

bool ClipboardService::copyCells(core::EntityId tableId, const CellRange& range, Action action)
{
    ServiceData& mine = data(this);
    app::DocumentSession& session = *mine.session;
    core::DocumentModel& model = session.model();

    core::Grid* grid = model.gridById(tableId);
    if (grid == nullptr || !range.isValid()) {
        emit failed(tr("无法复制这些单元格"));
        return false;
    }
    if (action == Action::Cut && grid->isQueryTable()) {
        emit failed(tr("查询表的结果不能剪切"));
        return false;
    }

    // The range is clamped to the table: a selection that reaches past the
    // last row or column copies what is there.
    CellRange cells = range.normalized();
    cells.row2 = std::min(cells.row2, grid->rowCount() - 1);
    cells.col2 = std::min(cells.col2, grid->colCount() - 1);
    if (cells.row1 >= grid->rowCount() || cells.col1 >= grid->colCount() || cells.rowCount() <= 0
        || cells.colCount() <= 0) {
        emit failed(tr("无法复制这些单元格"));
        return false;
    }

    // The display text drives text/plain and text/html.
    std::vector<std::vector<QString>> display;
    display.reserve(static_cast<std::size_t>(cells.rowCount()));
    for (int row = cells.row1; row <= cells.row2; ++row) {
        std::vector<QString>& line = display.emplace_back();
        line.reserve(static_cast<std::size_t>(cells.colCount()));
        for (int col = cells.col1; col <= cells.col2; ++col) {
            line.push_back(TableGraphicsItem::displayText(model, *grid, row, col));
        }
    }

    // The internal format: range size, source place and one record per
    // non-empty cell, with style and format as content JSON (a paste into
    // another document re-interns them; pool ids never travel). A formula
    // column's data rows travel as the values they show. Whole columns carry
    // their column formulas along (doc 01 section 4).
    const bool wholeColumns = cells.row1 == 0 && cells.row2 == grid->rowCount() - 1 && model.tableById(tableId) != nullptr;
    core::Json payload = core::Json::object();
    payload["rows"] = cells.rowCount();
    payload["cols"] = cells.colCount();
    payload["tableId"] = static_cast<std::int64_t>(tableId);
    payload["row1"] = cells.row1;
    payload["col1"] = cells.col1;
    payload["wholeColumns"] = wholeColumns;
    core::Json cellRecords = core::Json::array();
    for (int row = cells.row1; row <= cells.row2; ++row) {
        for (int col = cells.col1; col <= cells.col2; ++col) {
            const core::Cell* cell = nullptr;
            core::CellValue value;
            std::int32_t styleId = 0;
            std::int32_t formatId = 0;
            if (const core::Table* table = model.tableById(tableId); table != nullptr) {
                cell = storedCell(*table, row, col);
                if (cell != nullptr) {
                    value = cell->value;
                    styleId = cell->styleId;
                    formatId = cell->formatId;
                }
            } else {
                value = grid->valueAt(row, col);
                formatId = grid->formatIdAt(row, col);
            }
            const bool hasValue = !value.isEmpty();
            if (!hasValue && styleId == 0 && formatId == 0) {
                continue; // a blank cell is nothing to copy
            }
            core::Json record = core::Json::object();
            record["row"] = row - cells.row1;
            record["col"] = col - cells.col1;
            if (hasValue) {
                record["value"] = cellValueToJson(value);
            }
            if (styleId != 0) {
                if (const core::CellStyle* style = model.styles().find(styleId)) {
                    record["style"] = core::cellStyleToJson(*style);
                }
            }
            if (formatId != 0) {
                if (const core::CellFormat* format = model.formats().find(formatId)) {
                    record["format"] = core::cellFormatToJson(*format);
                }
            }
            cellRecords.push_back(std::move(record));
        }
    }
    payload["cells"] = std::move(cellRecords);

    // Every copied column, so that a paste knows which target columns become
    // formula columns and which become data columns again.
    if (wholeColumns) {
        const core::Table& table = *model.tableById(tableId);
        core::Json columns = core::Json::array();
        for (int col = cells.col1; col <= cells.col2; ++col) {
            const core::Table::Column& column = table.cols[static_cast<std::size_t>(col)];
            core::Json record = core::Json::object();
            record["col"] = col - cells.col1;
            record["colId"] = static_cast<std::int64_t>(column.id);
            if (column.isFormula()) {
                record["source"] = column.formulaSource;
                if (!column.formulaIr.empty()) {
                    record["ir"] = column.formulaIr;
                }
            }
            columns.push_back(std::move(record));
        }
        payload["columns"] = std::move(columns);
    }

    auto* mime = new QMimeData;
    const std::string dumped = payload.dump();
    mime->setData(QLatin1String(kCellsMime), QByteArray(dumped.c_str(), static_cast<qsizetype>(dumped.size())));
    const std::string text = tsvOf(display);
    mime->setData("text/plain", QByteArray(text.c_str(), static_cast<qsizetype>(text.size())));
    mime->setHtml(htmlOf(display));
    if (mine.clipboard != nullptr) {
        mine.clipboard->setMimeData(mime);
    } else {
        delete mime;
    }

    if (action == Action::Cut) {
        core::Table* table = model.tableById(tableId);
        std::vector<std::pair<core::CellKey, core::CellValue>> emptied;
        for (int row = cells.row1; row <= cells.row2; ++row) {
            for (int col = cells.col1; col <= cells.col2; ++col) {
                // What a formula column computes stays: its formula makes it.
                if (table->isComputed(row, col)) {
                    continue;
                }
                const core::Cell* cell = storedCell(*table, row, col);
                if (cell != nullptr && !cell->value.isEmpty()) {
                    // EditCellsCommand keeps the style, exactly what a cut wants.
                    emptied.emplace_back(core::CellKey{tableId, table->rowIdAt(row), table->colIdAt(col)},
                        core::CellValue{});
                }
            }
        }
        auto group = std::make_unique<GroupCommand>(tr("剪切单元格").toStdString());
        if (!emptied.empty()) {
            group->add(std::make_unique<app::EditCellsCommand>(std::move(emptied)));
        }
        // A formula column that is cut whole loses its formula with its
        // look: the paste puts both where the column goes.
        if (wholeColumns) {
            for (int col = cells.col1; col <= cells.col2; ++col) {
                if (table->cols[static_cast<std::size_t>(col)].isFormula()) {
                    group->add(std::make_unique<app::SetColumnFormulaCommand>(
                        core::ColumnKey{tableId, table->colIdAt(col)}, std::string()));
                }
            }
        }
        if (group->size() != 0 && !session.execute(std::move(group))) {
            emit failed(tr("无法剪切这些单元格"));
            return false;
        }
    }
    return true;
}

bool ClipboardService::pasteCells(core::EntityId tableId, int row, int col)
{
    ServiceData& mine = data(this);
    app::DocumentSession& session = *mine.session;
    core::DocumentModel& model = session.model();

    core::Grid* grid = model.gridById(tableId);
    if (grid == nullptr) {
        emit failed(tr("没有可粘贴进的表格"));
        return false;
    }
    core::Table* table = grid->isQueryTable() ? nullptr : model.tableById(tableId);
    if (table == nullptr) {
        emit failed(tr("查询表的结果不能覆盖"));
        return false;
    }
    const QMimeData* mime = mine.clipboard != nullptr ? mine.clipboard->mimeData() : nullptr;
    if (mime == nullptr) {
        emit failed(tr("剪贴板中没有可粘贴的内容"));
        return false;
    }

    auto group = std::make_unique<GroupCommand>(tr("粘贴单元格").toStdString());

    if (mime->hasFormat(QLatin1String(kCellsMime))) {
        // ---- OusiaSheets cells -------------------------------------------------------------
        const auto parsed = core::Json::parse(mime->data(QLatin1String(kCellsMime)).toStdString());
        if (!parsed.has_value() || !parsed->isObject()) {
            emit failed(tr("剪贴板中的单元格数据无法读取"));
            return false;
        }
        const core::Json& payload = *parsed;
        const auto sourceTableId = static_cast<core::EntityId>(payload["tableId"].toInt());
        const core::Json& records = payload["cells"];

        std::vector<std::pair<core::CellKey, core::CellValue>> edits;
        std::vector<StyleBatch> styleBatches;

        // Whole columns were copied: the column formulas come along. A source
        // column with a formula makes its target column a formula column, one
        // without makes it a data column again (doc 01 section 4).
        std::unordered_map<int, bool> formulaAfter; // target column -> has a formula once pasted
        if (payload["wholeColumns"].toBool()) {
            for (const core::Json& column : payload["columns"].elements()) {
                const int targetCol = col + static_cast<int>(column["col"].toInt());
                if (targetCol < 0 || targetCol >= table->colCount()) {
                    continue;
                }
                std::string source = column["source"].toString();
                if (!source.empty()) {
                    // The references follow the move by the same column
                    // distance; the source is rendered as they read here.
                    if (const core::Json* irJson = column.find("ir"); irJson != nullptr && irJson->isString()) {
                        if (const auto ir = formula::FormulaIr::parse(irJson->toString())) {
                            const formula::Location where{tableId, table->firstBodyRow(), targetCol};
                            source = formula::FormulaCompiler::renderSource(model,
                                formula::FormulaCompiler::shifted(model, *ir,
                                    core::ColumnKey{sourceTableId, static_cast<core::EntityId>(column["colId"].toInt())},
                                    core::ColumnKey{tableId, table->colIdAt(targetCol)}),
                                where);
                        }
                    }
                }
                formulaAfter[targetCol] = !source.empty();
                group->add(std::make_unique<app::SetColumnFormulaCommand>(
                    core::ColumnKey{tableId, table->colIdAt(targetCol)}, source, /*allowInvalid=*/true));
            }
        }

        for (const core::Json& record : records.elements()) {
            const int sourceRow = static_cast<int>(record["row"].toInt());
            const int sourceCol = static_cast<int>(record["col"].toInt());
            const int targetRow = row + sourceRow;
            const int targetCol = col + sourceCol;
            // What lands outside the table is skipped.
            if (targetRow < 0 || targetRow >= table->rowCount() || targetCol < 0 || targetCol >= table->colCount()) {
                continue;
            }
            const core::CellKey key{tableId, table->rowIdAt(targetRow), table->colIdAt(targetCol)};

            // A data row whose value a column formula computes — the column's
            // own, or the one the paste just gave it — is not written.
            const auto after = formulaAfter.find(targetCol);
            const bool computed = table->isBodyRow(targetRow)
                && (after != formulaAfter.end() ? after->second : table->isFormulaColumn(targetCol));
            if (!computed) {
                if (const core::Json* valueJson = record.find("value"); valueJson != nullptr) {
                    edits.emplace_back(key, cellValueFromJson(*valueJson));
                }
            }

            std::int32_t styleId = 0;
            std::int32_t formatId = 0;
            if (const core::Json* styleJson = record.find("style"); styleJson != nullptr && styleJson->isObject()) {
                styleId = model.internStyle(core::cellStyleFromJson(*styleJson));
            }
            if (const core::Json* formatJson = record.find("format"); formatJson != nullptr && formatJson->isObject()) {
                formatId = model.internFormat(core::cellFormatFromJson(*formatJson));
            }
            addStyleTarget(styleBatches, key, styleId, formatId);
        }

        if (!edits.empty()) {
            group->add(std::make_unique<app::EditCellsCommand>(std::move(edits)));
        }
        for (auto& batch : styleBatches) {
            group->add(
                std::make_unique<app::SetCellStylesCommand>(std::move(batch.keys), batch.styleId, batch.formatId));
        }
    } else if (mime->hasText()) {
        // ---- rectangular text (TSV or one field per line) -----------------------------------
        // Values only: a formula is a property of a column, which text cannot
        // carry (doc 01 section 4).
        const std::vector<std::vector<std::string>> rows = tableFromText(mime->text().toStdString());
        std::vector<std::pair<core::CellKey, core::CellValue>> edits;
        std::vector<StyleBatch> styleBatches;
        const std::int32_t percentFormatId
            = model.internFormat(core::CellFormat::defaultsFor(core::FormatKind::Percent));

        for (std::size_t r = 0; r < rows.size(); ++r) {
            for (std::size_t c = 0; c < rows[r].size(); ++c) {
                const int targetRow = row + static_cast<int>(r);
                const int targetCol = col + static_cast<int>(c);
                if (targetRow < 0 || targetRow >= table->rowCount() || targetCol < 0
                    || targetCol >= table->colCount()) {
                    continue;
                }
                const core::CellKey key{tableId, table->rowIdAt(targetRow), table->colIdAt(targetCol)};
                const std::string& field = rows[r][c];
                // Every field reads like typed input under the target's format.
                const core::ParsedInput parsed = core::parseCellInput(field, currentFormat(model, *table, key));
                edits.emplace_back(key, parsed.value);
                if (parsed.percentInput) {
                    addStyleTarget(styleBatches, key, 0, percentFormatId);
                }
            }
        }
        if (!edits.empty()) {
            group->add(std::make_unique<app::EditCellsCommand>(std::move(edits)));
        }
        for (auto& batch : styleBatches) {
            group->add(
                std::make_unique<app::SetCellStylesCommand>(std::move(batch.keys), batch.styleId, batch.formatId));
        }
    } else {
        emit failed(tr("剪贴板中没有可粘贴的内容"));
        return false;
    }

    if (group->size() == 0) {
        return true; // nothing landed inside the table: a harmless no-op
    }
    if (!session.execute(std::move(group))) {
        emit failed(tr("无法粘贴到这些单元格"));
        return false;
    }
    return true;
}

// ---- objects --------------------------------------------------------------------------------

bool ClipboardService::copyObjects(const std::vector<core::EntityId>& objectIds, Action action)
{
    ServiceData& mine = data(this);
    app::DocumentSession& session = *mine.session;
    core::DocumentModel& model = session.model();

    if (objectIds.empty()) {
        emit failed(tr("没有可复制的对象"));
        return false;
    }
    core::Sheet* sheet = nullptr;
    std::vector<std::unique_ptr<core::CanvasObject>> clones;
    core::Json objectRecords = core::Json::array();
    std::string names;
    for (const core::EntityId id : objectIds) {
        const core::CanvasObject* object = model.objectById(id);
        if (object == nullptr) {
            emit failed(tr("没有可复制的对象"));
            return false;
        }
        core::Sheet* home = model.sheetOfObject(id);
        if (sheet == nullptr) {
            sheet = home;
        } else if (home != sheet) {
            // The copies must land somewhere: everything from one sheet.
            emit failed(tr("只能复制同一工作表上的对象"));
            return false;
        }
        clones.push_back(object->clone());
        core::Json record = core::Json::object();
        record["id"] = static_cast<std::int64_t>(id);
        record["type"] = std::string(core::objectTypeName(object->type()));
        record["name"] = object->name();
        objectRecords.push_back(std::move(record));
        if (!names.empty()) {
            names.push_back('\n');
        }
        names += object->name();
    }

    core::Json payload = core::Json::object();
    payload["sheetId"] = static_cast<std::int64_t>(sheet != nullptr ? sheet->id : core::kInvalidId);
    payload["objects"] = std::move(objectRecords);

    mine.objectClones = std::move(clones);

    if (mine.clipboard != nullptr) {
        auto* mime = new QMimeData;
        const std::string dumped = payload.dump();
        mime->setData(QLatin1String(kObjectsMime), QByteArray(dumped.c_str(), static_cast<qsizetype>(dumped.size())));
        mime->setData("text/plain", QByteArray(names.c_str(), static_cast<qsizetype>(names.size())));
        mine.clipboard->setMimeData(mime);
    }

    if (action == Action::Cut) {
        if (!session.execute(std::make_unique<app::RemoveObjectsCommand>(objectIds))) {
            emit failed(tr("无法移除这些对象"));
            return false;
        }
    }
    return true;
}

bool ClipboardService::pasteObjects(core::EntityId sheetId, double offsetX, double offsetY)
{
    ServiceData& mine = data(this);
    app::DocumentSession& session = *mine.session;
    core::DocumentModel& model = session.model();

    if (model.sheetById(sheetId) == nullptr) {
        emit failed(tr("没有可粘贴进的工作表"));
        return false;
    }
    if (mine.objectClones.empty()) {
        emit failed(tr("剪贴板中没有可粘贴的对象"));
        return false;
    }

    // The objects of the clipboard go together (app::copyObject): each paste
    // becomes new objects under new ids, and the column formulas and charts of
    // the copies read the copies when what they read was copied along.
    auto group = std::make_unique<GroupCommand>(tr("粘贴对象").toStdString());
    app::CopyIds ids(model);
    for (const std::unique_ptr<core::CanvasObject>& clone : mine.objectClones) {
        (void)ids.copyOf(clone->id());
    }
    for (const std::unique_ptr<core::CanvasObject>& clone : mine.objectClones) {
        app::ObjectCopy copy = app::copyObject(model, *clone, sheetId, ids);
        const core::Rect bounds = copy.object->bounds();
        copy.object->setBounds(core::Rect{bounds.x + offsetX, bounds.y + offsetY, bounds.width, bounds.height});
        group->add(std::make_unique<app::AddObjectCommand>(std::move(copy.object)));
    }
    if (!session.execute(std::move(group))) {
        emit failed(tr("无法粘贴对象"));
        return false;
    }
    return true;
}

// ---- text -----------------------------------------------------------------------------------

std::vector<std::vector<std::string>> ClipboardService::tableFromText(std::string_view text)
{
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> fields;
    std::string field;
    // Rows end on "\r\n", "\n" or a lone "\r"; tabs split the fields; quotes
    // are taken literally.
    const auto endRow = [&]() {
        fields.push_back(std::move(field));
        field.clear();
        rows.push_back(std::move(fields));
        fields.clear();
    };
    bool rowStarted = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
                ++i;
            }
            endRow();
            rowStarted = false;
            continue;
        }
        rowStarted = true;
        if (c == '\t') {
            fields.push_back(std::move(field));
            field.clear();
        } else {
            field.push_back(c);
        }
    }
    if (rowStarted || !field.empty() || !fields.empty()) {
        endRow();
    }
    // A trailing line break does not make a row.
    if (!rows.empty() && rows.back().size() == 1 && rows.back().front().empty()) {
        rows.pop_back();
    }
    return rows;
}

} // namespace ousia::ui
