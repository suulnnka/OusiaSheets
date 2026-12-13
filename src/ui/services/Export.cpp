#include "ui/services/Export.h"

#include "app/DocumentSession.h"
#include "core/model/CanvasObject.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/util/Status.h"
#include "io/CsvCodec.h"
#include "io/JsonCodec.h"
#include "ui/CanvasObjectItem.h"
#include "ui/ObjectItems.h"
#include "ui/TableGraphicsItem.h"
#include "ui/Theme.h"

#include <QFile>
#include <QFileInfo>
#include <QGraphicsScene>
#include <QImage>
#include <QMargins>
#include <QPageLayout>
#include <QPageSize>
#include <QPdfWriter>
#include <QPainter>
#include <QString>
#include <QSvgGenerator>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace ousia::ui::files {
namespace {

// The used rectangle grows by this much, so nothing sits at the very edge.
constexpr double kGrow = 48;
// The default page when the sheet is empty.
constexpr double kDefaultWidth = 800.0;
constexpr double kDefaultHeight = 600.0;
// The paper margin of a PDF, in points.
constexpr double kPdfMargin = 24.0;
// QImage refuses to grow beyond this edge length.
constexpr double kMaxPixelEdge = 20000.0;

// ---- file helpers ---------------------------------------------------------------------------

bool writeTextFile(const std::string& path, const std::string& text, std::string* error)
{
    QFile file(QString::fromStdString(path));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error != nullptr) {
            *error = "无法写入文件：" + path;
        }
        return false;
    }
    file.write(text.data(), static_cast<qint64>(text.size()));
    return true;
}

// ---- the temporary scene --------------------------------------------------------------------

// The rectangle everything of *objects* sits in, grown a little; a default
// page when there is nothing.
QRectF usedRectOf(const std::vector<core::CanvasObject*>& objects)
{
    QRectF rect;
    bool any = false;
    for (const core::CanvasObject* object : objects) {
        if (object == nullptr || !object->isVisible()) {
            continue;
        }
        const QRectF bounds(object->x(), object->y(), std::max(object->width(), 1.0),
            std::max(object->height(), 1.0));
        rect = any ? rect.united(bounds) : bounds;
        any = true;
    }
    if (!any) {
        return QRectF(0.0, 0.0, kDefaultWidth, kDefaultHeight);
    }
    return rect.adjusted(-kGrow, -kGrow, kGrow, kGrow);
}

std::vector<core::CanvasObject*> objectsOf(const core::Sheet& sheet)
{
    std::vector<core::CanvasObject*> objects;
    objects.reserve(sheet.objects.size());
    for (const auto& object : sheet.objects) {
        objects.push_back(object.get());
    }
    return objects;
}

// The dotted canvas background, drawn straight onto the painter in device
// pixels; *scale* is how many pixels one scene unit becomes.
void drawDottedBackground(QPainter& painter, const QRectF& pixelRect, double scale)
{
    const Theme& look = theme();
    painter.save();
    painter.fillRect(pixelRect, look.canvasBackground);
    painter.setPen(Qt::NoPen);
    painter.setBrush(look.canvasDot);
    const double spacing = look.canvasDotSpacing * scale;
    const double radius = look.canvasDotRadius * scale;
    const double x0 = std::floor(pixelRect.left() / spacing) * spacing;
    const double y0 = std::floor(pixelRect.top() / spacing) * spacing;
    for (double y = y0; y <= pixelRect.bottom(); y += spacing) {
        for (double x = x0; x <= pixelRect.right(); x += spacing) {
            painter.drawEllipse(QPointF(x, y), radius, radius);
        }
    }
    painter.restore();
}

// One painter pass: the objects of *objects* as canvas items in a temporary
// scene, inactive (no strips, no selection frames), rendered onto *painter*
// so that *source* fills *target*.
bool renderArea(const core::DocumentModel& document, const std::vector<core::CanvasObject*>& objects,
    const QRectF& source, const QRectF& target, QPainter& painter)
{
    // Declared in this order: the items die before the scene they sit in.
    QGraphicsScene scene;
    std::vector<std::unique_ptr<QGraphicsItem>> items;
    items.reserve(objects.size());
    for (core::CanvasObject* object : objects) {
        if (object == nullptr) {
            continue;
        }
        std::unique_ptr<QGraphicsItem> item = createCanvasItem(document, *object);
        if (item == nullptr) {
            continue;
        }
        if (auto* table = dynamic_cast<TableGraphicsItem*>(item.get())) {
            table->setActive(false);
            table->setSelection(std::nullopt);
            table->syncGeometry();
        } else if (auto* plain = dynamic_cast<CanvasObjectItem*>(item.get())) {
            plain->setFrameShown(false);
            plain->syncFromModel();
        }
        item->setPos(object->x(), object->y());
        scene.addItem(item.get());
        items.push_back(std::move(item));
    }
    scene.setBackgroundBrush(Qt::NoBrush); // the dotted background below stays visible
    drawDottedBackground(painter, target, target.width() / std::max(source.width(), 1.0));
    scene.render(&painter, target, source, Qt::IgnoreAspectRatio);
    return painter.isActive();
}

const core::Sheet* sheetById(const core::DocumentModel& document, core::EntityId sheetId)
{
    return document.sheetById(sheetId);
}

const core::CanvasObject* objectById(const core::DocumentModel& document, core::EntityId objectId)
{
    return document.objectById(objectId);
}

bool fail(std::string* error, const std::string& message)
{
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

// ---- one export per painter target -----------------------------------------------------------

bool toPdf(const core::DocumentModel& document, const std::vector<core::CanvasObject*>& objects,
    const QRectF& used, const std::string& path, std::string* error)
{
    QPdfWriter writer(QString::fromStdString(path));
    writer.setResolution(72); // one point per scene unit
    writer.setPageSize(QPageSize(QSizeF(used.width() + 2 * kPdfMargin, used.height() + 2 * kPdfMargin),
        QPageSize::Point, "sheet", QPageSize::ExactMatch));
    writer.setPageMargins(QMarginsF(kPdfMargin, kPdfMargin, kPdfMargin, kPdfMargin), QPageLayout::Point);

    QPainter painter(&writer);
    if (!painter.isActive()) {
        return fail(error, "无法写入 PDF 文件：" + path);
    }
    const QRectF target(0.0, 0.0, writer.width(), writer.height());
    const bool ok = renderArea(document, objects, used, target, painter);
    painter.end();
    if (!ok) {
        return fail(error, "无法写入 PDF 文件：" + path);
    }
    return true;
}

bool toPng(const core::DocumentModel& document, const std::vector<core::CanvasObject*>& objects,
    const QRectF& used, const std::string& path, double scale, std::string* error)
{
    double pixelScale = scale > 0.0 ? scale : 1.0;
    pixelScale = std::min(pixelScale, kMaxPixelEdge / std::max(used.width(), 1.0));
    pixelScale = std::min(pixelScale, kMaxPixelEdge / std::max(used.height(), 1.0));
    const QSize pixels(std::max(1, static_cast<int>(std::ceil(used.width() * pixelScale))),
        std::max(1, static_cast<int>(std::ceil(used.height() * pixelScale))));

    QImage image(pixels, QImage::Format_ARGB32_Premultiplied);
    image.fill(theme().canvasBackground);
    QPainter painter(&image);
    if (!painter.isActive()) {
        return fail(error, "无法生成图片：" + path);
    }
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const bool ok = renderArea(document, objects, used, QRectF(image.rect()), painter);
    painter.end();
    if (!ok) {
        return fail(error, "无法生成图片：" + path);
    }
    if (!image.save(QString::fromStdString(path), "PNG")) {
        return fail(error, "无法写入 PNG 文件：" + path);
    }
    return true;
}

bool toSvg(const core::DocumentModel& document, const std::vector<core::CanvasObject*>& objects,
    const QRectF& used, const std::string& path, std::string* error)
{
    const QSize pixels(std::max(1, static_cast<int>(std::ceil(used.width()))),
        std::max(1, static_cast<int>(std::ceil(used.height()))));
    QSvgGenerator generator;
    generator.setFileName(QString::fromStdString(path));
    generator.setSize(pixels);
    generator.setViewBox(QRect(QPoint(0, 0), pixels));
    generator.setResolution(96);
    generator.setTitle(QString::fromStdString(path));

    QPainter painter(&generator);
    if (!painter.isActive()) {
        return fail(error, "无法写入 SVG 文件：" + path);
    }
    const bool ok = renderArea(document, objects, used, QRectF(QRect(QPoint(0, 0), pixels)), painter);
    painter.end();
    if (!ok) {
        return fail(error, "无法写入 SVG 文件：" + path);
    }
    return true;
}

// ---- body view of a grid --------------------------------------------------------------------

// A read-only view of the body cells of a grid: the header and footer rows
// and the header columns are cut off, so io::exportDelimited writes the body
// only when asked to.
class GridBodyView final : public core::Grid {
public:
    explicit GridBodyView(const core::Grid& base)
        : base_(base)
        , row0_(base.headerRows())
        , col0_(base.headerCols())
        , rows_(std::max(0, base.rowCount() - base.headerRows() - base.footerRows()))
        , cols_(std::max(0, base.colCount() - base.headerCols()))
    {
    }

    core::EntityId id() const override { return base_.id(); }
    const std::string& name() const override { return base_.name(); }
    int rowCount() const override { return rows_; }
    int colCount() const override { return cols_; }
    bool isQueryTable() const override { return base_.isQueryTable(); }

    int rowPos(core::EntityId rowId) const override
    {
        const int pos = base_.rowPos(rowId);
        return pos >= row0_ ? pos - row0_ : -1;
    }
    int colPos(core::EntityId colId) const override
    {
        const int pos = base_.colPos(colId);
        return pos >= col0_ ? pos - col0_ : -1;
    }
    core::EntityId rowIdAt(int rowPosValue) const override
    {
        return base_.rowIdAt(rowPosValue + row0_);
    }
    core::EntityId colIdAt(int colPosValue) const override
    {
        return base_.colIdAt(colPosValue + col0_);
    }

    int headerRows() const override { return 0; }
    int headerCols() const override { return 0; }
    int footerRows() const override { return 0; }
    bool isRowHidden(int rowPosValue) const override { return base_.isRowHidden(rowPosValue + row0_); }
    bool isColHidden(int colPosValue) const override { return base_.isColHidden(colPosValue + col0_); }

    bool hasCell(int rowPosValue, int colPosValue) const override
    {
        return base_.hasCell(rowPosValue + row0_, colPosValue + col0_);
    }
    const core::CellValue& valueAt(int rowPosValue, int colPosValue) const override
    {
        return base_.valueAt(rowPosValue + row0_, colPosValue + col0_);
    }
    std::int32_t formatIdAt(int rowPosValue, int colPosValue) const override
    {
        return base_.formatIdAt(rowPosValue + row0_, colPosValue + col0_);
    }
    core::EntityId columnByTitle(std::string_view title) const override
    {
        const int pos = base_.colPos(base_.columnByTitle(title));
        return pos >= col0_ && pos < col0_ + cols_ ? base_.colIdAt(pos) : core::kInvalidId;
    }

private:
    const core::Grid& base_;
    int row0_ = 0;
    int col0_ = 0;
    int rows_ = 0;
    int cols_ = 0;
};

} // namespace

// ---- sheets and objects ---------------------------------------------------------------------

bool sheetToPdf(const core::DocumentModel& document, core::EntityId sheetId, const std::string& path,
    std::string* error)
{
    const core::Sheet* sheet = sheetById(document, sheetId);
    if (sheet == nullptr) {
        return fail(error, "找不到工作表：" + path);
    }
    const std::vector<core::CanvasObject*> objects = objectsOf(*sheet);
    return toPdf(document, objects, usedRectOf(objects), path, error);
}

bool sheetToPng(const core::DocumentModel& document, core::EntityId sheetId, const std::string& path, double scale,
    std::string* error)
{
    const core::Sheet* sheet = sheetById(document, sheetId);
    if (sheet == nullptr) {
        return fail(error, "找不到工作表：" + path);
    }
    const std::vector<core::CanvasObject*> objects = objectsOf(*sheet);
    return toPng(document, objects, usedRectOf(objects), path, scale, error);
}

bool sheetToSvg(const core::DocumentModel& document, core::EntityId sheetId, const std::string& path,
    std::string* error)
{
    const core::Sheet* sheet = sheetById(document, sheetId);
    if (sheet == nullptr) {
        return fail(error, "找不到工作表：" + path);
    }
    const std::vector<core::CanvasObject*> objects = objectsOf(*sheet);
    return toSvg(document, objects, usedRectOf(objects), path, error);
}

bool objectToPdf(const core::DocumentModel& document, core::EntityId objectId, const std::string& path,
    std::string* error)
{
    const core::CanvasObject* object = objectById(document, objectId);
    if (object == nullptr) {
        return fail(error, "找不到对象：" + path);
    }
    auto* mutableObject = const_cast<core::CanvasObject*>(object);
    return toPdf(document, {mutableObject}, usedRectOf({mutableObject}), path, error);
}

bool objectToPng(const core::DocumentModel& document, core::EntityId objectId, const std::string& path, double scale,
    std::string* error)
{
    const core::CanvasObject* object = objectById(document, objectId);
    if (object == nullptr) {
        return fail(error, "找不到对象：" + path);
    }
    auto* mutableObject = const_cast<core::CanvasObject*>(object);
    return toPng(document, {mutableObject}, usedRectOf({mutableObject}), path, scale, error);
}

bool objectToSvg(const core::DocumentModel& document, core::EntityId objectId, const std::string& path,
    std::string* error)
{
    const core::CanvasObject* object = objectById(document, objectId);
    if (object == nullptr) {
        return fail(error, "找不到对象：" + path);
    }
    auto* mutableObject = const_cast<core::CanvasObject*>(object);
    return toSvg(document, {mutableObject}, usedRectOf({mutableObject}), path, error);
}

// ---- delimited text -------------------------------------------------------------------------

bool gridToCsv(const core::DocumentModel& document, core::EntityId gridId, const std::string& path, char delimiter,
    bool withBands, std::string* error)
{
    const core::Grid* grid = document.gridById(gridId);
    if (grid == nullptr) {
        return fail(error, "找不到表格：" + path);
    }
    // io::exportDelimited is the single source of truth for text export; the
    // body view cuts the bands off when they are not wanted.
    std::string text;
    if (withBands) {
        text = io::exportDelimited(*grid, delimiter, true, &document.formats());
    } else {
        GridBodyView body(*grid);
        text = io::exportDelimited(body, delimiter, true, &document.formats());
    }
    if (!writeTextFile(path, text, error)) {
        return false;
    }
    return true;
}

// ---- the whole document as JSON ---------------------------------------------------------------

bool documentToJson(const core::DocumentModel& document, const std::string& path, std::string* error)
{
    core::Json root = core::Json::object();
    root["title"] = document.settings().title;
    core::Json sheets = core::Json::array();
    for (const core::Sheet& sheet : document.sheets()) {
        core::Json sheetJson = core::Json::object();
        sheetJson["name"] = sheet.name;
        sheetJson["background"] = sheet.bgColor;
        core::Json objectRecords = core::Json::array();
        for (const auto& object : sheet.objects) {
            core::Json record = core::Json::object();
            record["type"] = std::string(core::objectTypeName(object->type()));
            record["name"] = object->name();
            record["x"] = object->x();
            record["y"] = object->y();
            record["width"] = object->width();
            record["height"] = object->height();
            record["payload"] = object->payload();
            if (const auto* table = dynamic_cast<const core::Table*>(object.get())) {
                const std::string grid = io::exportJson(*table, false, &document.formats());
                auto parsed = core::Json::parse(grid);
                record["grid"] = parsed.has_value() ? std::move(*parsed) : core::Json(nullptr);
            } else if (const auto* query = dynamic_cast<const core::QueryTable*>(object.get())) {
                record["sql"] = query->sqlText;
            }
            objectRecords.push_back(std::move(record));
        }
        sheetJson["objects"] = std::move(objectRecords);
        sheets.push_back(std::move(sheetJson));
    }
    root["sheets"] = std::move(sheets);
    return writeTextFile(path, root.dump(), error);
}

// ---- import ---------------------------------------------------------------------------------

bool importFile(app::DocumentSession& session, const std::string& path, core::EntityId sheetId, std::string* error)
{
    const QFileInfo info(QString::fromStdString(path));
    const QString suffix = info.suffix().toLower();

    QFile file(QString::fromStdString(path));
    if (!file.open(QIODevice::ReadOnly)) {
        return fail(error, "无法读取文件：" + path);
    }
    const std::string text = file.readAll().toStdString();

    // The active sheet, or the first one, when no sheet was named.
    core::DocumentModel& model = session.model();
    core::EntityId target = sheetId;
    if (target == core::kInvalidId) {
        target = model.settings().activeSheetId;
    }
    if (model.sheetById(target) == nullptr) {
        target = model.sheets().empty() ? core::kInvalidId : model.sheets().front().id;
    }
    if (target == core::kInvalidId) {
        return fail(error, "没有可导入进的工作表：" + path);
    }

    std::string name = info.completeBaseName().toStdString();
    if (name.empty()) {
        name = "导入";
    }

    core::Table* table = nullptr;
    core::Status status = core::Status::success();
    if (suffix == QLatin1String("csv") || suffix == QLatin1String("tsv") || suffix == QLatin1String("txt")) {
        io::DelimitedFormat format;
        format.separator = 0; // auto-detect
        format.hasHeader = true;
        status = io::importDelimited(model, target, text, format, name, table);
    } else if (suffix == QLatin1String("json")) {
        status = io::importJson(model, target, text, name, table);
    } else {
        return fail(error, "不支持的文件类型：" + path);
    }
    if (!status.ok) {
        return fail(error, path + ": " + status.message);
    }
    session.adoptExternalChanges();
    return true;
}

} // namespace ousia::ui::files
