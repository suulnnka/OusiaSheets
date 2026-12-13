// The per-sheet canvas: item creation and event-driven syncing on top of the
// existing item classes, plus the overlay layer of doc 02 section 3.1.
#include "ui/canvas/CanvasScene.h"

#include "app/DocumentSession.h"
#include "core/model/CanvasObject.h"
#include "core/model/Chart.h"
#include "core/model/Sheet.h"
#include "core/model/Table.h"
#include "ui/CanvasObjectItem.h"
#include "ui/ObjectItems.h"
#include "ui/TableGraphicsItem.h"
#include "ui/Theme.h"

#include <QGraphicsEllipseItem>
#include <QGraphicsRectItem>
#include <QGraphicsSimpleTextItem>
#include <QImage>
#include <QLineF>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>

namespace ousia::ui {

CanvasScene::CanvasScene(app::DocumentSession& session, core::EntityId sheetId, QObject* parent)
    : QGraphicsScene(parent)
    , session_(session)
    , sheetId_(sheetId)
{
    rebuild();
}

CanvasScene::~CanvasScene() = default;

void CanvasScene::ensureOverlays()
{
    // Everything the controller draws over the document sits on the guide
    // layers (doc 02 section 3.1). The items are created here and rebuilt
    // after QGraphicsScene::clear().
    rubberBand_ = new QGraphicsRectItem();
    rubberBand_->setZValue(kBandZ);
    rubberBand_->setPen(QPen(theme().selectionStroke, 1.0, Qt::DashLine));
    rubberBand_->setBrush(theme().rubberBand);
    rubberBand_->hide();
    addItem(rubberBand_);

    insertionLine_ = new QGraphicsLineItem();
    insertionLine_->setZValue(kBandZ);
    insertionLine_->setPen(QPen(theme().dropIndicator, 2.0));
    insertionLine_->hide();
    addItem(insertionLine_);

    autofillHandle_ = new QGraphicsEllipseItem(-4.5, -4.5, 9.0, 9.0);
    autofillHandle_->setZValue(kSelectionOverlayZ);
    autofillHandle_->setBrush(theme().autofillHandle);
    autofillHandle_->setPen(QPen(Qt::white, 1.0));
    autofillHandle_->hide();
    addItem(autofillHandle_);

    badgeBack_ = new QGraphicsRectItem();
    badgeBack_->setZValue(kBandZ);
    badgeBack_->setBrush(theme().selectionStroke);
    badgeBack_->setPen(Qt::NoPen);
    badgeBack_->hide();
    addItem(badgeBack_);
    badgeText_ = new QGraphicsSimpleTextItem(badgeBack_);
    badgeText_->setBrush(Qt::white);
    badgeText_->setFont(theme().sans(theme().chromeFontSize, QFont::Bold));
    badgeText_->hide();
}

TableGraphicsItem* CanvasScene::tableItem(core::EntityId id) const
{
    const auto it = items_.find(id);
    return it == items_.end() ? nullptr : dynamic_cast<TableGraphicsItem*>(it->second);
}

CanvasObjectItem* CanvasScene::objectItem(core::EntityId id) const
{
    const auto it = items_.find(id);
    return it == items_.end() ? nullptr : dynamic_cast<CanvasObjectItem*>(it->second);
}

QGraphicsItem* CanvasScene::itemFor(core::EntityId id) const
{
    const auto it = items_.find(id);
    return it == items_.end() ? nullptr : it->second;
}

std::vector<QGraphicsItem*> CanvasScene::documentItems() const
{
    std::vector<QGraphicsItem*> result;
    result.reserve(items_.size());
    for (const auto& [id, item] : items_) {
        (void)id;
        result.push_back(item);
    }
    return result;
}

QRectF CanvasScene::documentBounds() const
{
    QRectF bounds;
    for (const auto& [id, item] : items_) {
        (void)id;
        const QRectF itemBounds = item->mapRectToScene(item->boundingRect());
        bounds = bounds.isNull() ? itemBounds : bounds.united(itemBounds);
    }
    return bounds;
}

QGraphicsItem* CanvasScene::createItem(core::CanvasObject& object)
{
    std::unique_ptr<QGraphicsItem> created = createCanvasItem(session_.model(), object);
    QGraphicsItem* item = created.release();
    if (item == nullptr) {
        return nullptr;
    }
    addItem(item);
    items_[object.id()] = item;
    // Pictures decode through the session's media store.
    if (auto* image = dynamic_cast<ImageItem*>(item); image != nullptr) {
        image->setImageLoader([this](std::string_view sha) -> std::optional<QImage> {
            const std::string bytes = session_.mediaBytes(sha);
            if (bytes.empty()) {
                return std::nullopt;
            }
            return QImage::fromData(reinterpret_cast<const uchar*>(bytes.data()), static_cast<int>(bytes.size()));
        });
    }
    syncItem(object.id());
    return item;
}

void CanvasScene::removeItemFor(core::EntityId id)
{
    const auto it = items_.find(id);
    if (it == items_.end()) {
        return;
    }
    QGraphicsItem* item = it->second;
    items_.erase(it);
    delete item;
}

void CanvasScene::syncItem(core::EntityId id)
{
    const auto it = items_.find(id);
    if (it == items_.end()) {
        return;
    }
    QGraphicsItem* item = it->second;
    core::CanvasObject* object = session_.model().objectById(id);
    if (object == nullptr || object->sheetId() != sheetId_) {
        removeItemFor(id);
        return;
    }

    // A ReplaceObjectCommand swaps the model object for a new one: the item
    // holds a reference to the old and has to be rebuilt.
    const bool swapped = [item, object] {
        if (auto* table = dynamic_cast<TableGraphicsItem*>(item)) {
            return &table->grid() != dynamic_cast<core::Grid*>(object);
        }
        if (auto* plain = dynamic_cast<CanvasObjectItem*>(item)) {
            return &plain->object() != object;
        }
        return true;
    }();
    if (swapped) {
        removeItemFor(id);
        createItem(*object);
        return;
    }

    if (auto* table = dynamic_cast<TableGraphicsItem*>(item)) {
        table->syncGeometry();
        table->setPos(object->x(), object->y());
        table->setZValue(static_cast<double>(object->zIndex()));
        table->setVisible(object->isVisible());
        table->update();
        return;
    }
    if (auto* plain = dynamic_cast<CanvasObjectItem*>(item)) {
        if (auto* image = dynamic_cast<ImageItem*>(plain); image != nullptr) {
            // The object may name another picture now; the cache refills lazily.
            image->invalidateImage();
        }
        plain->syncFromModel();
    }
}

void CanvasScene::rebuild()
{
    items_.clear();
    clear(); // deletes the items and the overlays
    ensureOverlays();

    core::Sheet* sheet = session_.model().sheetById(sheetId_);
    if (sheet == nullptr) {
        return;
    }
    std::vector<core::CanvasObject*> objects;
    objects.reserve(sheet->objects.size());
    for (const auto& object : sheet->objects) {
        objects.push_back(object.get());
    }
    std::stable_sort(objects.begin(), objects.end(),
        [](const core::CanvasObject* a, const core::CanvasObject* b) { return a->zIndex() < b->zIndex(); });
    for (core::CanvasObject* object : objects) {
        createItem(*object);
    }
    showSelection(selection_);
}

void CanvasScene::applyEvents(const std::vector<core::DocumentChangeEvent>& events)
{
    // Events name objects and tables by id; the sheet is only set on
    // ObjectAdded, so membership is decided through the model and this
    // scene's item map.
    bool selectionVisualsDirty = false;
    for (const core::DocumentChangeEvent& event : events) {
        switch (event.kind) {
        case core::DocumentChangeEvent::Kind::DocumentReloaded:
            rebuild();
            continue;
        case core::DocumentChangeEvent::Kind::SheetRemoved:
            if (event.sheetId == sheetId_) {
                rebuild();
            }
            continue;
        default:
            break;
        }

        if (event.kind == core::DocumentChangeEvent::Kind::ObjectAdded) {
            if (core::CanvasObject* object = session_.model().objectById(event.objectId);
                object != nullptr && object->sheetId() == sheetId_) {
                createItem(*object);
                selectionVisualsDirty = true;
            }
            continue;
        }

        core::CanvasObject* object = session_.model().objectById(event.objectId);
        const bool livesHere = object != nullptr && object->sheetId() == sheetId_;
        switch (event.kind) {
        case core::DocumentChangeEvent::Kind::ObjectRemoved:
            removeItemFor(event.objectId);
            selectionVisualsDirty = true;
            break;
        case core::DocumentChangeEvent::Kind::ObjectChanged:
            if (livesHere) {
                syncItem(event.objectId);
                // The chart's source may have changed: its highlight follows.
                selectionVisualsDirty = selectionVisualsDirty || object->type() == core::ObjectType::Chart;
            } else {
                removeItemFor(event.objectId);
            }
            break;
        case core::DocumentChangeEvent::Kind::CellsChanged:
            // Only the content changed: a repaint, no geometry.
            if (TableGraphicsItem* item = tableItem(event.objectId)) {
                item->update();
            }
            break;
        case core::DocumentChangeEvent::Kind::RowsChanged:
        case core::DocumentChangeEvent::Kind::RowsRemoved:
        case core::DocumentChangeEvent::Kind::ColsChanged:
        case core::DocumentChangeEvent::Kind::ColsRemoved:
        case core::DocumentChangeEvent::Kind::TableOptionsChanged:
        case core::DocumentChangeEvent::Kind::MergedRangesChanged:
            if (livesHere) {
                syncItem(event.objectId);
            }
            selectionVisualsDirty = true;
            break;
        case core::DocumentChangeEvent::Kind::StylesChanged:
        case core::DocumentChangeEvent::Kind::FormatsChanged:
            for (QGraphicsItem* item : documentItems()) {
                if (auto* table = dynamic_cast<TableGraphicsItem*>(item)) {
                    table->update();
                }
            }
            break;
        default:
            break;
        }
    }
    if (selectionVisualsDirty) {
        showSelection(selection_);
    }
}

void CanvasScene::showSelection(const SelectionState& selection)
{
    selection_ = selection;
    const bool hasCells = selection.isCellSelection();
    for (const auto& [id, item] : items_) {
        if (auto* table = dynamic_cast<TableGraphicsItem*>(item)) {
            const bool active = id == selection.activeTable;
            table->setActive(active);
            std::optional<CellRange> cells;
            if (active && hasCells) {
                cells = selection.cells->normalized();
            } else if (active && !selection.cells.has_value()
                && std::find(selection.objects.begin(), selection.objects.end(), id) != selection.objects.end()) {
                // The table is selected as a whole: cover the entire grid.
                cells = CellRange{0, 0, table->grid().rowCount() - 1, table->grid().colCount() - 1};
            }
            table->setSelection(cells);
        } else if (auto* plain = dynamic_cast<CanvasObjectItem*>(item)) {
            const bool selected
                = std::find(selection.objects.begin(), selection.objects.end(), id) != selection.objects.end();
            plain->setFrameShown(selected);
        }
    }

    // The yellow autofill handle follows the cell selection.
    std::optional<QPointF> handle;
    if (hasCells) {
        if (TableGraphicsItem* item = tableItem(selection.activeTable); item != nullptr) {
            const QRectF rect = item->mapRectToScene(item->rangeRect(selection.cells->normalized()));
            handle = rect.bottomRight();
        }
    }
    setAutofillHandle(handle);

    // A chart that is selected alone shows the region it reads (PRD section 7.1).
    chartHighlights_ = !hasCells && selection.objects.size() == 1 ? chartSourceHighlight()
                                                                   : std::vector<ReferenceHighlight>{};
    applyHighlights();
    update();
}

std::vector<ReferenceHighlight> CanvasScene::chartSourceHighlight() const
{
    const auto* chart = dynamic_cast<const core::Chart*>(session_.model().objectById(selection_.objects.empty()
            ? core::kInvalidId
            : selection_.objects.front()));
    const std::optional<core::ChartSource> source = chart != nullptr ? core::chartSource(*chart) : std::nullopt;
    const TableGraphicsItem* item = source.has_value() ? tableItem(source->tableId) : nullptr;
    if (item == nullptr) {
        return {};
    }
    const core::Grid& grid = item->grid();
    const int top = grid.rowPos(source->startRowId);
    const int bottom = grid.rowPos(source->endRowId);
    const int left = grid.colPos(source->startColId);
    const int right = grid.colPos(source->endColId);
    if (top < 0 || bottom < 0 || left < 0 || right < 0) {
        return {};
    }
    ReferenceHighlight highlight;
    highlight.tableId = source->tableId;
    highlight.range = CellRange{std::min(top, bottom), std::min(left, right), std::max(top, bottom), std::max(left, right)};
    highlight.color = QColor("#8A6DE9");
    return {highlight};
}

void CanvasScene::applyHighlights()
{
    std::unordered_map<core::EntityId, std::vector<ReferenceHighlight>> byTable;
    for (const ReferenceHighlight& highlight : chartHighlights_) {
        byTable[highlight.tableId].push_back(highlight);
    }
    for (const ReferenceHighlight& highlight : highlights_) {
        byTable[highlight.tableId].push_back(highlight);
    }
    for (const auto& [id, item] : items_) {
        if (auto* table = dynamic_cast<TableGraphicsItem*>(item)) {
            const auto it = byTable.find(id);
            table->setReferenceHighlights(it == byTable.end() ? std::vector<ReferenceHighlight>{} : it->second);
        }
    }
}

void CanvasScene::showReferenceHighlights(const std::vector<ReferenceHighlight>& highlights)
{
    highlights_ = highlights;
    applyHighlights();
}

void CanvasScene::setSmartGuides(const std::vector<QLineF>& lines)
{
    for (QGraphicsLineItem* line : guideLines_) {
        delete line;
    }
    guideLines_.clear();
    guideLines_.reserve(lines.size());
    for (const QLineF& spec : lines) {
        auto* line = new QGraphicsLineItem(spec);
        line->setZValue(kGuideZ);
        line->setPen(QPen(theme().smartGuide, 1.0));
        addItem(line);
        guideLines_.push_back(line);
    }
}

void CanvasScene::setRubberBand(const std::optional<QRectF>& rect)
{
    if (rect.has_value() && !rect->isEmpty()) {
        rubberBand_->setRect(*rect);
        rubberBand_->show();
    } else {
        rubberBand_->hide();
    }
}

void CanvasScene::setInsertionLine(const std::optional<QLineF>& line)
{
    if (line.has_value()) {
        insertionLine_->setLine(*line);
        insertionLine_->show();
    } else {
        insertionLine_->hide();
    }
}

void CanvasScene::setAutofillHandle(const std::optional<QPointF>& pos)
{
    if (pos.has_value()) {
        autofillHandle_->setPos(*pos);
        autofillHandle_->show();
    } else {
        autofillHandle_->hide();
    }
}

void CanvasScene::setCountBadge(const QString& text, const std::optional<QPointF>& pos)
{
    if (!pos.has_value() || text.isEmpty()) {
        badgeBack_->hide();
        badgeText_->hide();
        return;
    }
    badgeText_->setText(text);
    const QRectF textBounds = badgeText_->boundingRect();
    badgeText_->setPos(-textBounds.width() / 2.0, -textBounds.height() / 2.0);
    badgeBack_->setRect(-textBounds.width() / 2.0 - 5.0, -textBounds.height() / 2.0 - 3.0, textBounds.width() + 10.0,
        textBounds.height() + 6.0);
    badgeBack_->setPos(*pos);
    badgeBack_->show();
    badgeText_->show();
}

void CanvasScene::drawBackground(QPainter* painter, const QRectF& exposed)
{
    const Theme& t = theme();
    painter->fillRect(exposed, t.canvasBackground);
    // The dotted canvas: dots fixed in scene coordinates.
    const double spacing = t.canvasDotSpacing;
    const double radius = t.canvasDotRadius;
    painter->setPen(Qt::NoPen);
    painter->setBrush(t.canvasDot);
    const double x1 = std::floor(exposed.left() / spacing) * spacing;
    const double y1 = std::floor(exposed.top() / spacing) * spacing;
    for (double y = y1; y <= exposed.bottom(); y += spacing) {
        for (double x = x1; x <= exposed.right(); x += spacing) {
            painter->drawEllipse(QPointF(x, y), radius, radius);
        }
    }
}

} // namespace ousia::ui
