// The canvas area of the window: the sheet tabs on top, the canvas of the
// active sheet (view, scene, interaction state machine and editors) in the
// middle, and the tool pages that take its place. This file is the facade;
// the pieces behind it live next to it in this folder.
#include "ui/canvas/CanvasArea.h"

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "core/model/Document.h"
#include "core/model/Sheet.h"
#include "core/model/Table.h"
#include "ui/canvas/CanvasInteractionController.h"
#include "ui/canvas/CanvasScene.h"
#include "ui/canvas/CanvasView.h"
#include "ui/canvas/CellInput.h"
#include "ui/canvas/SheetTabBar.h"

#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace ousia::ui {

class CanvasArea::Impl {
public:
    Impl(CanvasArea& outer, app::DocumentSession& session)
        : area(outer)
        , session(session)
    {
        build();
        wire();
        showInitialSheet();
    }

    CanvasArea& area;
    app::DocumentSession& session;

    CanvasView* view = nullptr;
    CanvasInteractionController* controller = nullptr;
    SheetTabBar* tabs = nullptr;
    QStackedWidget* pages = nullptr;
    QStringList toolTitles;
    core::EntityId sheetId = core::kInvalidId;
    int toolIndex = -1;
    std::unordered_map<core::EntityId, std::unique_ptr<CanvasScene>> scenes;
    std::unordered_set<core::EntityId> attachedSheets;
    // Zoom and scroll of the sheet on show are stored once the view rests.
    QTimer* viewSaveTimer = nullptr;

    // ---- construction ------------------------------------------------------------------

    void build()
    {
        auto* layout = new QVBoxLayout(&area);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);

        view = new CanvasView();
        controller = new CanvasInteractionController(session, *view);
        view->setController(controller);

        pages = new QStackedWidget(&area);
        pages->setObjectName("pages");
        pages->addWidget(view);

        layout->addWidget(tabs = makeTabBar(), 0);
        layout->addWidget(pages, 1);
    }

    SheetTabBar* makeTabBar()
    {
        auto* bar = new SheetTabBar(session, toolTitles, &area);
        bar->setObjectName("sheetTabs");
        connect(bar, &SheetTabBar::sheetSelected, bar, [this](core::EntityId sheet) { showSheet(sheet); });
        connect(bar, &SheetTabBar::toolSelected, bar, [this](int index) { showTool(index); });
        connect(bar, &SheetTabBar::newSheetRequested, &area, &CanvasArea::newSheetRequested);
        connect(bar, &SheetTabBar::sheetRenamed, &area, &CanvasArea::sheetRenamed);
        connect(bar, &SheetTabBar::sheetDeleteRequested, &area, &CanvasArea::sheetDeleteRequested);
        connect(bar, &SheetTabBar::sheetDuplicateRequested, &area, &CanvasArea::sheetDuplicateRequested);
        connect(bar, &SheetTabBar::sheetExportRequested, &area, &CanvasArea::sheetExportRequested);
        connect(bar, &SheetTabBar::sheetReordered, bar, [this](core::EntityId sheet, int index) {
            session.execute(std::make_unique<app::MoveSheetCommand>(sheet, index));
        });
        return bar;
    }

    void wire()
    {
        connect(controller, &CanvasInteractionController::selectionChanged, &area,
            [this](const SelectionState& selection) { emit area.selectionChanged(selection); });
        connect(controller, &CanvasInteractionController::editStateChanged, &area,
            [this](bool editing) { emit area.editStateChanged(editing); });
        connect(controller, &CanvasInteractionController::messageRaised, &area,
            [this](const QString& text) { emit area.messageRaised(text); });
        connect(controller, &CanvasInteractionController::contextMenuRequested, &area, &CanvasArea::contextMenuRequested);
        connect(controller, &CanvasInteractionController::sheetSwitchRequested, &area,
            [this](core::EntityId sheet) { showSheet(sheet); });
        connect(view, &CanvasView::zoomChanged, &area, [this](int percent) { emit area.zoomChanged(percent); });

        viewSaveTimer = new QTimer(&area);
        viewSaveTimer->setSingleShot(true);
        viewSaveTimer->setInterval(400);
        connect(viewSaveTimer, &QTimer::timeout, viewSaveTimer, [this] { saveViewState(); });
        connect(view, &CanvasView::viewportMoved, viewSaveTimer, [this] { viewSaveTimer->start(); });

        connect(&session, &app::DocumentSession::documentChanged, &area,
            [this](const std::vector<core::DocumentChangeEvent>& events) { applyDocumentEvents(events); });
        connect(&session, &app::DocumentSession::documentAboutToBeReplaced, &area, [this] { dropScenes(); });
        connect(&session, &app::DocumentSession::documentReplaced, &area, [this] { documentReplaced(); });
        connect(&session, &app::DocumentSession::recalculationChanged, &area, [this](bool) {
            // Nothing special: recalculated cells arrive through documentChanged slices.
        });
        connect(&session, &app::DocumentSession::messageRaised, &area, [this](const QString& text) {
            emit area.messageRaised(text);
        });
    }

    // A small helper so the lambdas above can use the right context object.
    void showInitialSheet()
    {
        const core::DocumentSettings settings = session.model().settings();
        core::EntityId initial = settings.activeSheetId;
        if (session.model().sheetById(initial) == nullptr) {
            initial = session.model().sheets().empty() ? core::kInvalidId : session.model().sheets().front().id;
        }
        showSheet(initial);
    }

    // ---- scenes ------------------------------------------------------------------------

    CanvasScene* sceneFor(core::EntityId id)
    {
        const auto it = scenes.find(id);
        if (it != scenes.end()) {
            return it->second.get();
        }
        auto scene = std::make_unique<CanvasScene>(session, id);
        CanvasScene* raw = scene.get();
        scenes.emplace(id, std::move(scene));
        return raw;
    }

    CanvasScene* currentScene()
    {
        return sheetId != core::kInvalidId ? sceneFor(sheetId) : nullptr;
    }

    void dropScenes()
    {
        controller->finishEditing(false);
        scenes.clear();
        attachedSheets.clear();
        view->setScene(nullptr);
        sheetId = core::kInvalidId;
        controller->clearSelection();
    }

    void documentReplaced()
    {
        tabs->reload();
        tabs->setCurrentTool(-1);
        toolIndex = -1;
        const core::DocumentSettings settings = session.model().settings();
        core::EntityId initial = settings.activeSheetId;
        if (session.model().sheetById(initial) == nullptr) {
            initial = session.model().sheets().empty() ? core::kInvalidId : session.model().sheets().front().id;
        }
        showSheet(initial);
    }

    void applyDocumentEvents(const std::vector<core::DocumentChangeEvent>& events)
    {
        for (auto& [id, scene] : scenes) {
            (void)id;
            scene->applyEvents(events);
        }
        // Selection repair runs after the items are back in shape.
        controller->repairAfterEvents(events);

        bool sheetsChanged = false;
        for (const core::DocumentChangeEvent& event : events) {
            switch (event.kind) {
            case core::DocumentChangeEvent::Kind::SheetAdded:
            case core::DocumentChangeEvent::Kind::SheetRemoved:
            case core::DocumentChangeEvent::Kind::SheetChanged:
            case core::DocumentChangeEvent::Kind::SheetsReordered:
            case core::DocumentChangeEvent::Kind::DocumentReloaded:
                sheetsChanged = true;
                break;
            default:
                break;
            }
        }
        if (sheetsChanged) {
            tabs->reload();
            tabs->setCurrentSheet(sheetId);
            if (toolIndex >= 0) {
                tabs->setCurrentTool(toolIndex);
            }
        }
    }

    // ---- sheets and tools ----------------------------------------------------------------

    void showSheet(core::EntityId id)
    {
        pages->setCurrentIndex(0);
        toolIndex = -1;
        if (id == core::kInvalidId) {
            sheetId = core::kInvalidId;
            view->setScene(nullptr);
            tabs->setCurrentSheet(core::kInvalidId);
            emit area.currentSheetChanged(core::kInvalidId);
            return;
        }
        sheetId = id;
        CanvasScene* scene = sceneFor(id);
        const bool firstAttach = attachedSheets.insert(id).second;
        view->setScene(scene);
        tabs->setCurrentSheet(id);
        tabs->setCurrentTool(-1);
        if (firstAttach) {
            // The sheet's stored view state applies on the first show: the
            // zoom now, the scroll once the view has laid itself out for it.
            if (const core::Sheet* sheet = session.model().sheetById(id); sheet != nullptr) {
                if (sheet->zoom > 0.0) {
                    const int percent = static_cast<int>(std::lround(sheet->zoom * 100.0));
                    if (percent != view->zoomPercent() && percent >= 25 && percent <= 400) {
                        view->setZoomPercent(percent);
                    }
                }
                const double left = sheet->scrollX;
                const double top = sheet->scrollY;
                QTimer::singleShot(0, &area, [this, left, top] { showSceneCorner(QPointF(left, top)); });
            }
        }
        emit area.currentSheetChanged(id);
    }

    // Scrolls so that *corner* is the top-left of the viewport.
    void showSceneCorner(const QPointF& corner)
    {
        if (view->scene() == nullptr) {
            return;
        }
        const QRectF visible = view->visibleSceneRect();
        view->centerOn(corner + QPointF(visible.width() / 2.0, visible.height() / 2.0));
    }

    // Remembers where the sheet was left, so that it opens there again.
    void saveViewState()
    {
        if (sheetId == core::kInvalidId || view->scene() == nullptr) {
            return;
        }
        const QRectF visible = view->visibleSceneRect();
        session.storeSheetView(sheetId, view->zoomPercent() / 100.0, visible.left(), visible.top());
    }

    void showTool(int index)
    {
        if (index < 0 || index >= toolTitles.size()) {
            return;
        }
        pages->setCurrentIndex(index + 1);
        toolIndex = index;
        tabs->setCurrentTool(index);
        emit area.toolShown(index);
    }
};

// ---- facade ------------------------------------------------------------------------------------

CanvasArea::CanvasArea(app::DocumentSession& session, QWidget* parent)
    : QWidget(parent)
    , impl_(std::make_unique<Impl>(*this, session))
{
}

CanvasArea::~CanvasArea()
{
    // The widgets belong to the area and outlive the implementation object,
    // and still signal while they are torn down: nothing of theirs may reach
    // the implementation once it is gone.
    delete impl_->viewSaveTimer;
    impl_->view->disconnect(this);
    impl_->controller->disconnect(this);
    impl_->tabs->disconnect(this);
    impl_->session.disconnect(this);
}

const SelectionState& CanvasArea::selection() const
{
    return impl_->controller->selection();
}

core::EntityId CanvasArea::currentSheet() const
{
    return impl_->pages->currentIndex() == 0 ? impl_->sheetId : core::kInvalidId;
}

int CanvasArea::currentTool() const
{
    return impl_->pages->currentIndex() >= 1 ? impl_->pages->currentIndex() - 1 : -1;
}

int CanvasArea::zoomPercent() const
{
    return impl_->view->zoomPercent();
}

bool CanvasArea::isEditing() const
{
    return impl_->controller->isEditing();
}

void CanvasArea::showSheet(core::EntityId sheetId)
{
    impl_->showSheet(sheetId);
}

void CanvasArea::addToolPage(const QString& title, QWidget* page)
{
    impl_->toolTitles.append(title);
    impl_->pages->addWidget(page);
    // The tab bar takes its tool list from construction; rebuild it with the
    // new one and restore what was current.
    const core::EntityId sheet = impl_->sheetId;
    const int tool = impl_->toolIndex;
    const int previousIndex = impl_->pages->currentIndex();
    if (impl_->tabs != nullptr) {
        delete impl_->tabs;
        impl_->tabs = nullptr;
    }
    impl_->tabs = impl_->makeTabBar();
    static_cast<QVBoxLayout*>(this->layout())->insertWidget(0, impl_->tabs);
    impl_->tabs->setCurrentSheet(sheet);
    if (tool >= 0) {
        impl_->tabs->setCurrentTool(tool);
    }
    if (previousIndex >= 0 && previousIndex < impl_->pages->count()) {
        impl_->pages->setCurrentIndex(previousIndex);
    }
}

void CanvasArea::showTool(int index)
{
    impl_->showTool(index);
}

void CanvasArea::setSelection(const SelectionState& selection)
{
    impl_->controller->setSelection(selection);
}

void CanvasArea::focusObject(core::EntityId objectId)
{
    impl_->controller->focusObject(objectId);
}

void CanvasArea::focusCell(core::EntityId tableId, int row, int col)
{
    impl_->controller->focusCell(tableId, row, col);
}

QPointF CanvasArea::viewportCenter() const
{
    return impl_->view->mapToScene(impl_->view->viewport()->rect().center());
}

QRectF CanvasArea::visibleSceneRect() const
{
    return impl_->view->visibleSceneRect();
}

QPointF CanvasArea::freePosition(const QSizeF& size) const
{
    CanvasScene* scene = impl_->currentScene();
    const QRectF viewportScene = impl_->view->visibleSceneRect();
    QPointF candidate;
    const QRectF bounds = scene != nullptr ? scene->documentBounds() : QRectF();
    if (scene != nullptr && !bounds.isNull()) {
        // Start right of the content.
        candidate = QPointF(bounds.right() + 40.0, bounds.top());
    } else {
        candidate = viewportScene.center() - QPointF(size.width() / 2.0, size.height() / 2.0);
    }
    // Step right; every so often drop down a row until a free spot shows up.
    const QPointF start = candidate;
    for (int i = 0; i < 400; ++i) {
        const QRectF rect(candidate, size);
        bool taken = false;
        if (scene != nullptr) {
            for (QGraphicsItem* item : scene->documentItems()) {
                if (item->sceneBoundingRect().intersects(rect)) {
                    taken = true;
                    break;
                }
            }
        }
        if (!taken) {
            return candidate;
        }
        candidate.setX(candidate.x() + 40.0);
        if (i % 20 == 19) {
            candidate.setX(start.x());
            candidate.setY(candidate.y() + size.height() + 40.0);
        }
    }
    return candidate;
}

void CanvasArea::setZoomPercent(int percent)
{
    impl_->view->setZoomPercent(percent);
}

void CanvasArea::zoomIn()
{
    impl_->view->zoomIn();
}

void CanvasArea::zoomOut()
{
    impl_->view->zoomOut();
}

void CanvasArea::zoomToFit()
{
    impl_->view->zoomToFit();
}

bool CanvasArea::commitCellText(core::EntityId tableId, int row, int col, const QString& text)
{
    const core::Table* table = impl_->session.model().tableById(tableId);
    if (table == nullptr || row < 0 || col < 0 || row >= table->rowCount() || col >= table->colCount()) {
        return false;
    }
    const core::CellKey key{tableId, table->rowIdAt(row), table->colIdAt(col)};
    return commitCellInput(impl_->session, key, text.toStdString());
}

void CanvasArea::selectAll()
{
    impl_->controller->selectAll();
}

void CanvasArea::deleteSelection()
{
    impl_->controller->deleteSelection();
}

void CanvasArea::mergeSelection()
{
    impl_->controller->mergeSelection();
}

void CanvasArea::unmergeSelection()
{
    impl_->controller->unmergeSelection();
}

void CanvasArea::finishEditing(bool commit)
{
    impl_->controller->finishEditing(commit);
}

void CanvasArea::editColumnFormula(core::EntityId tableId, int col, int row)
{
    impl_->controller->editColumnFormula(tableId, col, row);
}

void CanvasArea::clearColumnFormula(core::EntityId tableId, int col)
{
    impl_->controller->clearColumnFormula(tableId, col);
}

} // namespace ousia::ui
