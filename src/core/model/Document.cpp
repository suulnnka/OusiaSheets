#include "core/model/Document.h"

#include "core/util/Clock.h"
#include "core/util/Text.h"

#include <algorithm>
#include <array>
#include <limits>
#include <random>
#include <utility>

namespace ousia::core {

namespace {

constexpr std::int64_t kOrderKeyStep = 65536;

std::int64_t parseMetaInt(const std::string& text, std::int64_t fallback)
{
    const auto value = parseNumber(trim(text));
    if (!value || *value < 0 || *value > 9.2e18) {
        return fallback;
    }
    return static_cast<std::int64_t>(*value);
}

std::string randomUuid()
{
    std::random_device device;
    std::array<unsigned, 16> bytes{};
    for (auto& byte : bytes) {
        byte = device() & 0xFFu;
    }
    bytes[6] = (bytes[6] & 0x0Fu) | 0x40u; // version 4
    bytes[8] = (bytes[8] & 0x3Fu) | 0x80u; // RFC 4122 variant
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(36);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            out.push_back('-');
        }
        out.push_back(kHex[bytes[i] >> 4]);
        out.push_back(kHex[bytes[i] & 0x0Fu]);
    }
    return out;
}

template <typename Axis>
std::vector<std::int64_t> orderKeysOf(const std::vector<Axis>& axis)
{
    std::vector<std::int64_t> keys;
    keys.reserve(axis.size());
    for (const auto& item : axis) {
        keys.push_back(item.orderKey);
    }
    return keys;
}

} // namespace

DocumentChangeEvent DocumentChangeEvent::make(Kind kind, EntityId objectId, EntityId sheetId)
{
    DocumentChangeEvent event;
    event.kind = kind;
    event.objectId = objectId;
    event.sheetId = sheetId;
    return event;
}

DocumentModel::DocumentModel() = default;

DocumentModel::~DocumentModel() = default;

EntityId DocumentModel::allocId()
{
    return nextId_++;
}

void DocumentModel::reserveId(EntityId id)
{
    if (id != kInvalidId && id >= nextId_) {
        nextId_ = id + 1;
    }
}

std::int32_t DocumentModel::internStyle(const CellStyle& style)
{
    if (const std::int32_t existing = styles_.lookup(style); existing != 0) {
        return existing;
    }
    const std::int32_t id = styles_.intern(style);
    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::StylesChanged);
    event.poolIds.push_back(id);
    note(event);
    return id;
}

std::int32_t DocumentModel::internFormat(const CellFormat& format)
{
    if (const std::int32_t existing = formats_.lookup(format); existing != 0) {
        return existing;
    }
    const std::int32_t id = formats_.intern(format);
    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::FormatsChanged);
    event.poolIds.push_back(id);
    note(event);
    return id;
}

std::string DocumentModel::meta(std::string_view key, std::string fallback) const
{
    const auto it = meta_.find(std::string(key));
    return it == meta_.end() ? std::move(fallback) : it->second;
}

void DocumentModel::setMeta(std::string_view key, std::string_view value)
{
    const std::string name(key);
    const auto it = meta_.find(name);
    if (it != meta_.end() && it->second == value) {
        return;
    }
    meta_[name] = std::string(value);
    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::MetaChanged);
    event.text = name;
    note(event);
}

std::vector<std::pair<std::string, std::string>> DocumentModel::metaItems() const
{
    std::vector<std::pair<std::string, std::string>> items;
    for (const auto& [key, value] : meta_) {
        if (!value.empty()) {
            items.emplace_back(key, value);
        }
    }
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return items;
}

DocumentSettings DocumentModel::settings() const
{
    DocumentSettings settings;
    settings.title = meta("title");
    settings.locale = meta("locale", settings.locale);
    settings.defaultCurrency = meta("default_currency", settings.defaultCurrency);
    settings.defaultFontFamily = meta("default_font_family", settings.defaultFontFamily);
    if (const auto size = parseNumber(meta("default_font_size")); size && *size > 0) {
        settings.defaultFontSize = *size;
    }
    settings.autoRecalc = meta("recalc_mode", "auto") != "manual";
    settings.jsTimeoutMs = static_cast<int>(parseMetaInt(meta("js_timeout_ms"), settings.jsTimeoutMs));
    settings.sqlTimeoutMs = static_cast<int>(parseMetaInt(meta("sql_timeout_ms"), settings.sqlTimeoutMs));
    settings.activeSheetId = static_cast<EntityId>(parseMetaInt(meta("active_sheet_id"), 0));
    return settings;
}

void DocumentModel::setSettings(const DocumentSettings& settings)
{
    setMeta("title", settings.title);
    setMeta("locale", settings.locale);
    setMeta("default_currency", settings.defaultCurrency);
    setMeta("default_font_family", settings.defaultFontFamily);
    setMeta("default_font_size", shortestNumber(settings.defaultFontSize));
    setMeta("recalc_mode", settings.autoRecalc ? "auto" : "manual");
    setMeta("js_timeout_ms", std::to_string(settings.jsTimeoutMs));
    setMeta("sql_timeout_ms", std::to_string(settings.sqlTimeoutMs));
    setMeta("active_sheet_id", settings.activeSheetId == kInvalidId ? "0" : std::to_string(settings.activeSheetId));
}

Sheet* DocumentModel::sheetById(EntityId id) const
{
    for (auto& sheet : sheets_) {
        if (sheet.id == id) {
            return const_cast<Sheet*>(&sheet);
        }
    }
    return nullptr;
}

Sheet* DocumentModel::sheetByName(std::string_view name) const
{
    for (auto& sheet : sheets_) {
        if (sheet.name == name) {
            return const_cast<Sheet*>(&sheet);
        }
    }
    return nullptr;
}

CanvasObject* DocumentModel::objectById(EntityId id) const
{
    const auto it = objectIndex_.find(id);
    return it == objectIndex_.end() ? nullptr : it->second;
}

Sheet* DocumentModel::sheetOfObject(EntityId objectId) const
{
    const CanvasObject* object = objectById(objectId);
    return object != nullptr ? sheetById(object->sheetId()) : nullptr;
}

Grid* DocumentModel::gridById(EntityId id) const
{
    return dynamic_cast<Grid*>(objectById(id));
}

Grid* DocumentModel::gridByName(EntityId sheetId, std::string_view name) const
{
    const Sheet* sheet = sheetById(sheetId);
    if (sheet == nullptr) {
        return nullptr;
    }
    for (const auto& object : sheet->objects) {
        if (auto* grid = dynamic_cast<Grid*>(object.get()); grid != nullptr && grid->name() == name) {
            return grid;
        }
    }
    return nullptr;
}

Grid* DocumentModel::gridByQualifiedPath(std::string_view sheetName, std::string_view tableName) const
{
    const Sheet* sheet = sheetByName(sheetName);
    return sheet != nullptr ? gridByName(sheet->id, tableName) : nullptr;
}

std::vector<Grid*> DocumentModel::grids() const
{
    std::vector<Grid*> out;
    for (const auto& sheet : sheets_) {
        for (const auto& object : sheet.objects) {
            if (auto* grid = dynamic_cast<Grid*>(object.get())) {
                out.push_back(grid);
            }
        }
    }
    return out;
}

bool DocumentModel::isValidObjectName(std::string_view name)
{
    if (name.empty() || name != trim(name) || name.find("::") != std::string_view::npos) {
        return false;
    }
    for (const char c : name) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) {
            return false;
        }
    }
    return true;
}

bool DocumentModel::isObjectNameTaken(EntityId sheetId, std::string_view name, EntityId exceptId) const
{
    const Sheet* sheet = sheetById(sheetId);
    return sheet != nullptr && sheet->isNameTaken(name, exceptId);
}

std::string DocumentModel::uniqueObjectName(EntityId sheetId, std::string_view base) const
{
    std::string stem(trim(base));
    if (stem.empty()) {
        stem = "对象";
    }
    if (!isObjectNameTaken(sheetId, stem)) {
        return stem;
    }
    for (std::int64_t n = 2; n < 1000000; ++n) {
        std::string candidate = stem;
        candidate += ' ';
        candidate += std::to_string(n);
        if (!isObjectNameTaken(sheetId, candidate)) {
            return candidate;
        }
    }
    return stem + " " + std::to_string(nowUnixMs());
}

std::string DocumentModel::uniqueSheetName(std::string_view base) const
{
    std::string stem(trim(base));
    if (stem.empty()) {
        stem = "工作表";
    }
    if (sheetByName(stem) == nullptr) {
        return stem;
    }
    for (std::int64_t n = 2; n < 1000000; ++n) {
        std::string candidate = stem;
        candidate += ' ';
        candidate += std::to_string(n);
        if (sheetByName(candidate) == nullptr) {
            return candidate;
        }
    }
    return stem + " " + std::to_string(nowUnixMs());
}

void DocumentModel::noteCell(EntityId tableId, EntityId rowId, EntityId colId)
{
    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::CellsChanged, tableId);
    event.cells.push_back(CellKey{tableId, rowId, colId});
    note(event);
}

void DocumentModel::noteCells(EntityId tableId, const std::vector<CellKey>& cells)
{
    if (cells.empty()) {
        return;
    }
    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::CellsChanged, tableId);
    event.cells = cells;
    note(event);
}

void DocumentModel::noteObject(EntityId objectId)
{
    const CanvasObject* object = objectById(objectId);
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::ObjectChanged, objectId,
        object != nullptr ? object->sheetId() : kInvalidId));
}

void DocumentModel::noteRow(EntityId tableId, EntityId rowId)
{
    noteRows(tableId, std::vector<EntityId>{rowId});
}

void DocumentModel::noteRows(EntityId tableId, const std::vector<EntityId>& rowIds)
{
    noteRowsAs(tableId, rowIds, DocumentChangeEvent::RowChange::Record);
}

void DocumentModel::noteRowsInserted(EntityId tableId, const std::vector<EntityId>& rowIds)
{
    noteRowsAs(tableId, rowIds, DocumentChangeEvent::RowChange::Inserted);
}

void DocumentModel::noteRowsReordered(EntityId tableId, const std::vector<EntityId>& rowIds)
{
    noteRowsAs(tableId, rowIds, DocumentChangeEvent::RowChange::Reordered);
}

void DocumentModel::noteRowsAs(EntityId tableId, const std::vector<EntityId>& rowIds,
    DocumentChangeEvent::RowChange change)
{
    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::RowsChanged, tableId);
    event.rowIds = rowIds;
    event.rowChange = change;
    note(event);
}

void DocumentModel::noteColumn(EntityId tableId, EntityId colId)
{
    noteColumnsAs(tableId, std::vector<EntityId>{colId}, DocumentChangeEvent::ColumnChange::Record);
}

void DocumentModel::noteColumnsInserted(EntityId tableId, const std::vector<EntityId>& colIds)
{
    noteColumnsAs(tableId, colIds, DocumentChangeEvent::ColumnChange::Inserted);
}

void DocumentModel::noteColumnsAs(EntityId tableId, const std::vector<EntityId>& colIds,
    DocumentChangeEvent::ColumnChange change)
{
    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::ColsChanged, tableId);
    event.colIds = colIds;
    event.colChange = change;
    note(event);
}

void DocumentModel::setColumnFormula(EntityId tableId, EntityId colId, std::string source, std::string ir)
{
    Table* table = tableById(tableId);
    Table::Column* column = table != nullptr ? table->column(colId) : nullptr;
    if (column == nullptr || (column->formulaSource == source && column->formulaIr == ir)) {
        return;
    }
    column->formulaSource = std::move(source);
    column->formulaIr = std::move(ir);
    noteColumn(tableId, colId);
}

void DocumentModel::noteTableOptions(EntityId tableId)
{
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::TableOptionsChanged, tableId));
}

Sheet& DocumentModel::addSheet(std::string name)
{
    if (name.empty() || sheetByName(name) != nullptr) {
        name = uniqueSheetName(name.empty() ? "工作表" : name);
    }
    const std::int64_t now = nowUnixMs();
    const std::int64_t orderKey = sheets_.empty() ? 0 : sheets_.back().orderKey + kOrderKeyStep;
    Sheet& sheet = sheets_.emplace_back();
    sheet.id = allocId();
    sheet.name = std::move(name);
    sheet.orderKey = orderKey;
    sheet.createdAt = now;
    sheet.updatedAt = now;
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::SheetAdded, kInvalidId, sheet.id));
    return sheet;
}

Sheet& DocumentModel::adoptSheet(EntityId id, std::string name)
{
    reserveId(id);
    Sheet& sheet = sheets_.emplace_back();
    sheet.id = id;
    sheet.name = std::move(name);
    return sheet;
}

bool DocumentModel::removeSheet(EntityId sheetId)
{
    if (sheets_.size() <= 1) {
        return false;
    }
    const auto it = std::find_if(sheets_.begin(), sheets_.end(), [sheetId](const Sheet& sheet) { return sheet.id == sheetId; });
    if (it == sheets_.end()) {
        return false;
    }
    for (const auto& object : it->objects) {
        objectIndex_.erase(object->id());
    }
    sheets_.erase(it);
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::SheetRemoved, kInvalidId, sheetId));
    return true;
}

bool DocumentModel::renameSheet(EntityId sheetId, std::string_view name)
{
    Sheet* sheet = sheetById(sheetId);
    if (sheet == nullptr || !isValidObjectName(name)) {
        return false;
    }
    if (const Sheet* other = sheetByName(name); other != nullptr && other->id != sheetId) {
        return false;
    }
    sheet->name = std::string(name);
    sheet->updatedAt = nowUnixMs();
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::SheetChanged, kInvalidId, sheetId));
    return true;
}

void DocumentModel::renumberSheetOrderKeys()
{
    for (std::size_t i = 0; i < sheets_.size(); ++i) {
        sheets_[i].orderKey = static_cast<std::int64_t>(i) * kOrderKeyStep;
    }
}

bool DocumentModel::moveSheet(EntityId sheetId, int newIndex)
{
    const int count = static_cast<int>(sheets_.size());
    if (newIndex < 0 || newIndex >= count) {
        return false;
    }
    const int from = static_cast<int>(std::find_if(sheets_.begin(), sheets_.end(),
        [sheetId](const Sheet& sheet) { return sheet.id == sheetId; }) - sheets_.begin());
    if (from >= count || from == newIndex) {
        return false;
    }
    Sheet sheet = std::move(sheets_[static_cast<std::size_t>(from)]);
    sheets_.erase(sheets_.begin() + from);
    sheets_.insert(sheets_.begin() + newIndex, std::move(sheet));
    renumberSheetOrderKeys();
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::SheetsReordered));
    return true;
}

void DocumentModel::setSheetAppearance(EntityId sheetId, std::string_view bgColor, bool showGrid)
{
    Sheet* sheet = sheetById(sheetId);
    if (sheet == nullptr) {
        return;
    }
    sheet->bgColor = std::string(bgColor);
    sheet->showGrid = showGrid;
    sheet->updatedAt = nowUnixMs();
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::SheetChanged, kInvalidId, sheetId));
}

void DocumentModel::setSheetView(EntityId sheetId, double zoom, double scrollX, double scrollY)
{
    Sheet* sheet = sheetById(sheetId);
    if (sheet == nullptr) {
        return;
    }
    sheet->zoom = zoom;
    sheet->scrollX = scrollX;
    sheet->scrollY = scrollY;
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::SheetViewChanged, kInvalidId, sheetId));
}

Table& DocumentModel::addTable(EntityId sheetId, std::string name, double x, double y, int rowCount, int colCount)
{
    auto table = std::make_unique<Table>(kInvalidId, sheetId, std::move(name));
    table->setBounds(Rect{x, y, 0.0, 0.0});
    // The rows counted include the header row, which every table has.
    rowCount = std::clamp(rowCount, Table::kHeaderRow + 1, 1000000);
    colCount = std::clamp(colCount, 1, 16384);
    for (int c = 0; c < colCount; ++c) {
        table->appendColumn(allocId(), static_cast<std::int64_t>(c) * Table::kOrderKeyStep, table->options.defaultColWidth);
    }
    for (int r = 0; r < rowCount; ++r) {
        table->appendRow(allocId(), static_cast<std::int64_t>(r) * Table::kOrderKeyStep, table->options.defaultRowHeight);
    }
    return addObject(std::move(table));
}

bool DocumentModel::removeObject(EntityId objectId)
{
    Sheet* sheet = sheetOfObject(objectId);
    if (sheet == nullptr) {
        return false;
    }
    auto& objects = sheet->objects;
    const auto it = std::find_if(objects.begin(), objects.end(), [objectId](const auto& object) { return object->id() == objectId; });
    if (it == objects.end()) {
        return false;
    }
    objects.erase(it);
    objectIndex_.erase(objectId);
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::ObjectRemoved, objectId, sheet->id));
    return true;
}

bool DocumentModel::renameObject(EntityId objectId, std::string_view name)
{
    CanvasObject* object = objectById(objectId);
    if (object == nullptr || !isValidObjectName(name)) {
        return false;
    }
    if (const Sheet* sheet = sheetById(object->sheetId()); sheet->isNameTaken(name, objectId)) {
        return false;
    }
    object->setName(std::string(name));
    noteObject(objectId);
    return true;
}

void DocumentModel::setObjectBounds(EntityId objectId, Rect bounds)
{
    CanvasObject* object = objectById(objectId);
    if (object == nullptr) {
        return;
    }
    object->setBounds(bounds);
    object->syncBounds();
    noteObject(objectId);
}

void DocumentModel::setObjectRotation(EntityId objectId, double degrees)
{
    if (CanvasObject* object = objectById(objectId)) {
        object->setRotation(degrees);
        noteObject(objectId);
    }
}

void DocumentModel::setObjectLocked(EntityId objectId, bool locked)
{
    if (CanvasObject* object = objectById(objectId)) {
        object->setLocked(locked);
        noteObject(objectId);
    }
}

void DocumentModel::setObjectVisible(EntityId objectId, bool visible)
{
    if (CanvasObject* object = objectById(objectId)) {
        object->setVisible(visible);
        noteObject(objectId);
    }
}

bool DocumentModel::bringForward(EntityId objectId)
{
    Sheet* sheet = sheetOfObject(objectId);
    if (sheet == nullptr) {
        return false;
    }
    auto& objects = sheet->objects;
    for (std::size_t i = 0; i + 1 < objects.size(); ++i) {
        if (objects[i]->id() == objectId) {
            std::swap(objects[i], objects[i + 1]);
            objects[i]->setZIndex(static_cast<int>(i));
            objects[i + 1]->setZIndex(static_cast<int>(i + 1));
            noteObject(objects[i]->id());
            noteObject(objects[i + 1]->id());
            return true;
        }
    }
    return false;
}

bool DocumentModel::sendBackward(EntityId objectId)
{
    Sheet* sheet = sheetOfObject(objectId);
    if (sheet == nullptr) {
        return false;
    }
    auto& objects = sheet->objects;
    for (std::size_t i = 1; i < objects.size(); ++i) {
        if (objects[i]->id() == objectId) {
            std::swap(objects[i - 1], objects[i]);
            objects[i - 1]->setZIndex(static_cast<int>(i - 1));
            objects[i]->setZIndex(static_cast<int>(i));
            noteObject(objects[i - 1]->id());
            noteObject(objects[i]->id());
            return true;
        }
    }
    return false;
}

bool DocumentModel::bringToFront(EntityId objectId)
{
    Sheet* sheet = sheetOfObject(objectId);
    if (sheet == nullptr) {
        return false;
    }
    auto& objects = sheet->objects;
    const auto it = std::find_if(objects.begin(), objects.end(), [objectId](const auto& object) { return object->id() == objectId; });
    if (it == objects.end() || it + 1 == objects.end()) {
        return false;
    }
    auto object = std::move(*it);
    objects.erase(it);
    objects.push_back(std::move(object));
    for (std::size_t i = 0; i < objects.size(); ++i) {
        objects[i]->setZIndex(static_cast<int>(i));
        noteObject(objects[i]->id());
    }
    return true;
}

bool DocumentModel::sendToBack(EntityId objectId)
{
    Sheet* sheet = sheetOfObject(objectId);
    if (sheet == nullptr) {
        return false;
    }
    auto& objects = sheet->objects;
    const auto it = std::find_if(objects.begin(), objects.end(), [objectId](const auto& object) { return object->id() == objectId; });
    if (it == objects.end() || it == objects.begin()) {
        return false;
    }
    auto object = std::move(*it);
    objects.erase(it);
    objects.insert(objects.begin(), std::move(object));
    for (std::size_t i = 0; i < objects.size(); ++i) {
        objects[i]->setZIndex(static_cast<int>(i));
        noteObject(objects[i]->id());
    }
    return true;
}

std::vector<EntityId> DocumentModel::insertRows(EntityId tableId, int pos, int count)
{
    Table* table = tableById(tableId);
    if (table == nullptr || count <= 0) {
        return {};
    }
    // A renumbering rewrites every order key of the table; detect it through a
    // row that already existed before the insertion.
    const EntityId probeId = table->rowIdAt(table->rowCount() - 1);
    const std::int64_t probeKey = table->rows.empty() ? 0 : table->rows.back().orderKey;

    std::vector<EntityId> ids;
    ids.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        ids.push_back(table->insertRow(pos + i, allocId()).id);
    }
    table->syncBounds();

    const int probePos = table->rowPos(probeId);
    const bool renumbered = probePos >= 0 && table->rows[static_cast<std::size_t>(probePos)].orderKey != probeKey;
    // A renumbering rewrites every order key: those rows are reported on their
    // own, so that the inserted ones stay recognisable as such.
    if (renumbered) {
        noteRows(tableId, table->rowIds());
    }
    noteRowsInserted(tableId, ids);
    return ids;
}

std::vector<EntityId> DocumentModel::insertColumns(EntityId tableId, int pos, int count)
{
    Table* table = tableById(tableId);
    if (table == nullptr || count <= 0) {
        return {};
    }
    const EntityId probeId = table->colIdAt(table->colCount() - 1);
    const std::int64_t probeKey = table->cols.empty() ? 0 : table->cols.back().orderKey;

    std::vector<EntityId> ids;
    ids.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        ids.push_back(table->insertColumn(pos + i, allocId()).id);
    }
    table->syncBounds();

    // A renumbering rewrites every order key: those columns are reported on
    // their own, so that the inserted ones stay recognisable as such.
    const int probePos = table->colPos(probeId);
    if (probePos >= 0 && table->cols[static_cast<std::size_t>(probePos)].orderKey != probeKey) {
        noteColumnsAs(tableId, table->colIds(), DocumentChangeEvent::ColumnChange::Record);
    }
    noteColumnsInserted(tableId, ids);
    return ids;
}

void DocumentModel::removeRows(EntityId tableId, int pos, int count)
{
    Table* table = tableById(tableId);
    if (table == nullptr || count <= 0) {
        return;
    }
    // The header row (row 0) is never removed.
    pos = std::clamp(pos, Table::kHeaderRow + 1, table->rowCount());
    count = std::clamp(count, 0, table->rowCount() - pos);
    if (count == 0) {
        return;
    }
    const std::size_t mergedBefore = table->mergedRanges.size();
    table->eraseMergedIntersecting(pos, 0, count, table->colCount());
    const std::vector<EntityId> removed = table->eraseRows(pos, count);
    table->syncBounds();

    if (table->mergedRanges.size() != mergedBefore) {
        note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::MergedRangesChanged, tableId));
    }
    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::RowsRemoved, tableId);
    event.rowIds = removed;
    note(event);
}

void DocumentModel::removeColumns(EntityId tableId, int pos, int count)
{
    Table* table = tableById(tableId);
    if (table == nullptr || count <= 0) {
        return;
    }
    pos = std::clamp(pos, 0, table->colCount());
    count = std::clamp(count, 0, table->colCount() - pos);
    if (count == 0) {
        return;
    }
    const std::size_t mergedBefore = table->mergedRanges.size();
    table->eraseMergedIntersecting(0, pos, table->rowCount(), count);
    // Cells of the removed columns disappear with their column.
    for (auto& row : table->rows) {
        for (int i = 0; i < count; ++i) {
            row.cells.erase(table->cols[static_cast<std::size_t>(pos + i)].id);
        }
    }
    const std::vector<EntityId> removed = table->eraseColumns(pos, count);
    table->syncBounds();

    if (table->mergedRanges.size() != mergedBefore) {
        note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::MergedRangesChanged, tableId));
    }
    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::ColsRemoved, tableId);
    event.colIds = removed;
    note(event);
}

void DocumentModel::moveRows(EntityId tableId, int fromPos, int count, int toPos)
{
    Table* table = tableById(tableId);
    if (table == nullptr) {
        return;
    }
    const std::vector<std::int64_t> before = orderKeysOf(table->rows);
    table->moveRows(fromPos, count, toPos);
    table->syncBounds();

    std::vector<EntityId> changed;
    for (std::size_t i = 0; i < table->rows.size(); ++i) {
        if (table->rows[i].orderKey != before[i]) {
            changed.push_back(table->rows[i].id);
        }
    }
    noteRowsReordered(tableId, changed);
}

void DocumentModel::moveColumns(EntityId tableId, int fromPos, int count, int toPos)
{
    Table* table = tableById(tableId);
    if (table == nullptr) {
        return;
    }
    const std::vector<std::int64_t> before = orderKeysOf(table->cols);
    table->moveColumns(fromPos, count, toPos);
    table->syncBounds();

    DocumentChangeEvent event = DocumentChangeEvent::make(DocumentChangeEvent::Kind::ColsChanged, tableId);
    for (std::size_t i = 0; i < table->cols.size(); ++i) {
        if (table->cols[i].orderKey != before[i]) {
            event.colIds.push_back(table->cols[i].id);
        }
    }
    note(event);
}

void DocumentModel::reorderRows(EntityId tableId, const std::vector<EntityId>& rowIdsInOrder)
{
    Table* table = tableById(tableId);
    if (table == nullptr) {
        return;
    }
    table->reorderRows(rowIdsInOrder);
    noteRowsReordered(tableId, table->rowIds());
}

void DocumentModel::setRowHeight(EntityId tableId, int rowPos, double height)
{
    Table* table = tableById(tableId);
    if (table == nullptr || rowPos < 0 || rowPos >= table->rowCount()) {
        return;
    }
    table->rows[static_cast<std::size_t>(rowPos)].height = std::max(1.0, height);
    table->syncBounds();
    noteRow(tableId, table->rows[static_cast<std::size_t>(rowPos)].id);
}

void DocumentModel::setColumnWidth(EntityId tableId, int colPos, double width)
{
    Table* table = tableById(tableId);
    if (table == nullptr || colPos < 0 || colPos >= table->colCount()) {
        return;
    }
    table->cols[static_cast<std::size_t>(colPos)].width = std::max(1.0, width);
    table->syncBounds();
    noteColumn(tableId, table->cols[static_cast<std::size_t>(colPos)].id);
}

void DocumentModel::setRowHidden(EntityId tableId, int rowPos, bool hidden)
{
    Table* table = tableById(tableId);
    // The header row is always shown.
    if (table == nullptr || rowPos <= Table::kHeaderRow || rowPos >= table->rowCount()) {
        return;
    }
    table->rows[static_cast<std::size_t>(rowPos)].hidden = hidden;
    table->syncBounds();
    noteRow(tableId, table->rows[static_cast<std::size_t>(rowPos)].id);
}

void DocumentModel::setColumnHidden(EntityId tableId, int colPos, bool hidden)
{
    Table* table = tableById(tableId);
    if (table == nullptr || colPos < 0 || colPos >= table->colCount()) {
        return;
    }
    table->cols[static_cast<std::size_t>(colPos)].hidden = hidden;
    table->syncBounds();
    noteColumn(tableId, table->cols[static_cast<std::size_t>(colPos)].id);
}

void DocumentModel::setRowFilteredOut(EntityId tableId, int rowPos, bool filteredOut)
{
    Table* table = tableById(tableId);
    // The header row is never filtered out.
    if (table == nullptr || rowPos <= Table::kHeaderRow || rowPos >= table->rowCount()) {
        return;
    }
    table->rows[static_cast<std::size_t>(rowPos)].filteredOut = filteredOut;
    noteRow(tableId, table->rows[static_cast<std::size_t>(rowPos)].id);
}

void DocumentModel::setRowStyle(EntityId tableId, int rowPos, std::int32_t styleId)
{
    Table* table = tableById(tableId);
    if (table == nullptr || rowPos < 0 || rowPos >= table->rowCount()) {
        return;
    }
    table->rows[static_cast<std::size_t>(rowPos)].styleId = styleId;
    noteRow(tableId, table->rows[static_cast<std::size_t>(rowPos)].id);
}

void DocumentModel::setColumnStyle(EntityId tableId, int colPos, std::int32_t styleId)
{
    Table* table = tableById(tableId);
    if (table == nullptr || colPos < 0 || colPos >= table->colCount()) {
        return;
    }
    table->cols[static_cast<std::size_t>(colPos)].styleId = styleId;
    noteColumn(tableId, table->cols[static_cast<std::size_t>(colPos)].id);
}

void DocumentModel::setTableOptions(EntityId tableId, const Table::Options& options)
{
    Table* table = tableById(tableId);
    if (table == nullptr) {
        return;
    }
    Table::Options clamped = options;
    clamped.footerRows = std::clamp(clamped.footerRows, 0, Table::kMaxFooterRows);
    clamped.defaultRowHeight = std::max(1.0, clamped.defaultRowHeight);
    clamped.defaultColWidth = std::max(1.0, clamped.defaultColWidth);
    if (table->options == clamped) {
        return;
    }
    table->options = clamped;
    table->syncBounds();
    noteTableOptions(tableId);
}

void DocumentModel::setSortRules(EntityId tableId, std::string json)
{
    Table* table = tableById(tableId);
    if (table == nullptr || table->sortRulesJson == json) {
        return;
    }
    table->sortRulesJson = std::move(json);
    noteTableOptions(tableId);
}

void DocumentModel::setFilterRules(EntityId tableId, std::string json)
{
    Table* table = tableById(tableId);
    if (table == nullptr || table->filterRulesJson == json) {
        return;
    }
    table->filterRulesJson = std::move(json);
    noteTableOptions(tableId);
}

void DocumentModel::setConditionalRules(EntityId tableId, std::string json)
{
    Table* table = tableById(tableId);
    if (table == nullptr || table->conditionalRulesJson == json) {
        return;
    }
    table->conditionalRulesJson = std::move(json);
    noteTableOptions(tableId);
}

Cell& DocumentModel::cellAt(EntityId tableId, EntityId rowId, EntityId colId)
{
    noteCell(tableId, rowId, colId);
    Table* table = tableById(tableId);
    if (table == nullptr) {
        static thread_local Cell kScratch;
        kScratch = Cell{};
        return kScratch;
    }
    return table->cellOrCreate(rowId, colId);
}

Cell& DocumentModel::cellAtPos(EntityId tableId, int rowPos, int colPos)
{
    Table* table = tableById(tableId);
    if (table == nullptr) {
        static thread_local Cell kScratch;
        kScratch = Cell{};
        return kScratch;
    }
    return cellAt(tableId, table->rowIdAt(rowPos), table->colIdAt(colPos));
}

void DocumentModel::eraseCell(EntityId tableId, EntityId rowId, EntityId colId)
{
    Table* table = tableById(tableId);
    if (table == nullptr) {
        return;
    }
    table->eraseCell(rowId, colId);
    noteCell(tableId, rowId, colId);
}

void DocumentModel::pruneCell(EntityId tableId, EntityId rowId, EntityId colId)
{
    if (Table* table = tableById(tableId)) {
        table->pruneCell(rowId, colId);
    }
}

void DocumentModel::setCellStyle(EntityId tableId, EntityId rowId, EntityId colId, std::int32_t styleId)
{
    noteCell(tableId, rowId, colId);
    if (Table* table = tableById(tableId)) {
        Cell& cell = table->cellOrCreate(rowId, colId);
        cell.styleId = styleId;
        table->pruneCell(rowId, colId);
    }
}

void DocumentModel::setCellFormat(EntityId tableId, EntityId rowId, EntityId colId, std::int32_t formatId)
{
    noteCell(tableId, rowId, colId);
    if (Table* table = tableById(tableId)) {
        Cell& cell = table->cellOrCreate(rowId, colId);
        cell.formatId = formatId;
        table->pruneCell(rowId, colId);
    }
}

bool DocumentModel::crossesBand(int startPos, int endPos, int headerCount, int footerCount, int totalCount)
{
    const int bodyEnd = totalCount - footerCount;
    const auto band = [headerCount, bodyEnd](int pos) { return pos < headerCount ? 0 : (pos >= bodyEnd ? 2 : 1); };
    return band(startPos) != band(endPos);
}

bool DocumentModel::mergeCells(EntityId tableId, int startRow, int startCol, int endRow, int endCol)
{
    Table* table = tableById(tableId);
    if (table == nullptr) {
        return false;
    }
    startRow = std::clamp(startRow, 0, table->rowCount() - 1);
    endRow = std::clamp(endRow, 0, table->rowCount() - 1);
    startCol = std::clamp(startCol, 0, table->colCount() - 1);
    endCol = std::clamp(endCol, 0, table->colCount() - 1);
    if (endRow < startRow) std::swap(startRow, endRow);
    if (endCol < startCol) std::swap(startCol, endCol);
    if (startRow == endRow && startCol == endCol) {
        return false;
    }
    // Header and footer bands are structural: never merge across them.
    if (crossesBand(startRow, endRow, table->headerRows(), table->footerRows(), table->rowCount())) {
        return false;
    }

    table->eraseMergedIntersecting(startRow, startCol, endRow - startRow + 1, endCol - startCol + 1);
    MergedRange range;
    range.id = allocId();
    range.startRowId = table->rowIdAt(startRow);
    range.startColId = table->colIdAt(startCol);
    range.endRowId = table->rowIdAt(endRow);
    range.endColId = table->colIdAt(endCol);
    table->mergedRanges.push_back(range);
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::MergedRangesChanged, tableId));
    return true;
}

void DocumentModel::unmergeCells(EntityId tableId, int rowPos, int colPos)
{
    Table* table = tableById(tableId);
    if (table == nullptr) {
        return;
    }
    const MergedRange* range = table->mergedRangeAt(rowPos, colPos);
    if (range == nullptr) {
        return;
    }
    const EntityId rangeId = range->id;
    std::erase_if(table->mergedRanges, [rangeId](const MergedRange& item) { return item.id == rangeId; });
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::MergedRangesChanged, tableId));
}

void DocumentModel::setQueryResult(EntityId queryTableId, QueryResult result)
{
    QueryTable* table = queryTableById(queryTableId);
    if (table == nullptr) {
        return;
    }
    table->setResult(std::move(result));
    table->lastError.clear();
    table->lastRunAt = nowUnixMs();
    table->refreshColumnCache(formats_);
    table->syncBounds();
    noteObject(queryTableId);
}

void DocumentModel::setQueryError(EntityId queryTableId, std::string message)
{
    QueryTable* table = queryTableById(queryTableId);
    if (table == nullptr) {
        return;
    }
    table->setResult(QueryResult{});
    table->lastError = std::move(message);
    table->lastRunAt = nowUnixMs();
    table->refreshColumnCache(formats_);
    table->syncBounds();
    noteObject(queryTableId);
}

void DocumentModel::refreshQueryTableCache(EntityId queryTableId)
{
    QueryTable* table = queryTableById(queryTableId);
    if (table == nullptr) {
        return;
    }
    table->refreshColumnCache(formats_);
    table->syncBounds();
    noteObject(queryTableId);
}

void DocumentModel::setCustomFunctions(std::vector<CustomFunction> functions)
{
    if (functions == customFunctions_) {
        return;
    }
    customFunctions_ = std::move(functions);
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::CustomFunctionsChanged));
}

void DocumentModel::setSqlQueries(std::vector<SavedSqlQuery> queries)
{
    if (queries == sqlQueries_) {
        return;
    }
    sqlQueries_ = std::move(queries);
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::SqlQueriesChanged));
}

void DocumentModel::clearAll()
{
    sheets_.clear();
    objectIndex_.clear();
    styles_.clear();
    formats_.clear();
    customFunctions_.clear();
    sqlQueries_.clear();
    meta_.clear();
    nextId_ = 1;
}

void DocumentModel::resetToNew()
{
    clearAll();
    meta_["doc_uuid"] = randomUuid();
    meta_["created_at"] = formatIsoTimestamp(nowUnixMs());
    meta_["locale"] = "zh_CN";
    meta_["default_currency"] = "CNY";
    meta_["recalc_mode"] = "auto";
    meta_["js_timeout_ms"] = "2000";
    meta_["sql_timeout_ms"] = "3000";

    // Build the starter content silently: observers only learn about the
    // complete document through the single DocumentReloaded event.
    DocumentChangeEventSink* sink = eventSink_;
    eventSink_ = nullptr;
    Sheet& sheet = addSheet("概览");
    meta_["active_sheet_id"] = std::to_string(sheet.id);
    addTable(sheet.id, "", 120.0, 110.0, 6, 3);
    eventSink_ = sink;
    note(DocumentChangeEvent::make(DocumentChangeEvent::Kind::DocumentReloaded));
}

} // namespace ousia::core
