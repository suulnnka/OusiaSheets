// The tabs under the toolbar (PRD section 2.1.2): a "+" on the left, one tab
// per sheet, then one per tool page. The bar only asks; the window runs the
// commands.
#include "ui/canvas/SheetTabBar.h"

#include "app/DocumentSession.h"

#include "core/model/Document.h"
#include "ui/Theme.h"

#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QToolButton>

#include <algorithm>

namespace ousia::ui {

namespace {
constexpr int kBarHeight = 32;
constexpr int kPlusWidth = 34;
constexpr int kTabMinWidth = 76;
constexpr int kTabMaxWidth = 196;
constexpr int kTabGap = 2;
constexpr int kRenameEditorMinWidth = 90;
} // namespace

// ---- the painted strip ----------------------------------------------------------------------

class SheetTabBar::Tabs : public QWidget {
public:
    struct Entry {
        QString title;
        core::EntityId sheetId = core::kInvalidId;
        int toolIndex = -1; // >= 0 for a tool page
    };

    explicit Tabs(SheetTabBar& bar)
        : bar_(bar)
    {
        setObjectName("sheetTabStrip");
        setMouseTracking(true);
        setFocusPolicy(Qt::NoFocus);

        rename_ = new QLineEdit(this);
        rename_->hide();
        connect(rename_, &QLineEdit::returnPressed, this, [this] { finishRename(true); });
        rename_->installEventFilter(this);
        setFocusProxy(rename_);
    }

    std::vector<Entry> entries;
    int current = -1;
    int hoverIndex = -1;
    int pressedIndex = -1;
    QPoint pressPos;
    int dragIndex = -1;
    int dropBoundary = -1;

    void finishRename(bool commit)
    {
        if (renameEntry_ < 0 || renameEntry_ >= static_cast<int>(entries.size())) {
            rename_->hide();
            renameEntry_ = -1;
            return;
        }
        const Entry entry = entries.at(static_cast<std::size_t>(renameEntry_));
        const QString name = rename_->text();
        const int entryIndex = renameEntry_;
        rename_->hide();
        renameEntry_ = -1;
        setFocusProxy(nullptr);
        if (commit && !name.isEmpty() && name != entry.title) {
            emit bar_.sheetRenamed(entry.sheetId, name);
        } else {
            (void)entryIndex;
        }
        update();
    }

    void startRename(int index)
    {
        if (index < 0 || index >= static_cast<int>(entries.size()) || entries.at(static_cast<std::size_t>(index)).sheetId == core::kInvalidId) {
            return;
        }
        renameEntry_ = index;
        rename_->setText(entries.at(static_cast<std::size_t>(index)).title);
        rename_->setGeometry(tabRect(index).adjusted(2, 2, -2, -2));
        rename_->show();
        rename_->raise();
        rename_->selectAll();
        rename_->setFocus();
    }

    int tabAt(const QPoint& pos) const
    {
        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            if (tabRect(i).contains(pos)) {
                return i;
            }
        }
        return -1;
    }

    QRect tabRect(int index) const
    {
        if (index < 0 || index >= static_cast<int>(entries.size())) {
            return {};
        }
        const QFontMetrics metrics(font());
        int x = 4;
        for (int i = 0; i < index; ++i) {
            x += tabWidth(entries.at(static_cast<std::size_t>(i)), metrics) + kTabGap;
        }
        const int width = tabWidth(entries.at(static_cast<std::size_t>(index)), metrics);
        return {x, 2, width, kBarHeight - 4};
    }

    int tabWidth(const Entry& entry, const QFontMetrics& metrics) const
    {
        return std::clamp(metrics.horizontalAdvance(entry.title) + 30, kTabMinWidth, kTabMaxWidth);
    }

    QSize sizeHint() const override
    {
        const QFontMetrics metrics(font());
        int width = 4;
        for (const Entry& entry : entries) {
            width += tabWidth(entry, metrics) + kTabGap;
        }
        return {std::max(width, 60), kBarHeight};
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == rename_ && event->type() == QEvent::KeyPress) {
            if (auto* key = static_cast<QKeyEvent*>(event); key->key() == Qt::Key_Escape) {
                renameEntry_ = -1;
                rename_->hide();
                return true;
            }
        }
        if (watched == rename_ && event->type() == QEvent::FocusOut && renameEntry_ >= 0) {
            finishRename(true);
            return true;
        }
        return QWidget::eventFilter(watched, event);
    }

protected:
    void paintEvent(QPaintEvent* /*event*/) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const Theme& t = theme();
        painter.fillRect(rect(), QColor("#F4F5F7"));

        // Bottom hairline across the full tab strip.
        painter.setPen(QPen(QColor("#E2E5EB"), 1.0));
        painter.drawLine(0, height() - 1, width(), height() - 1);

        int sheetCount = 0;
        for (const Entry& entry : entries) {
            if (entry.sheetId != core::kInvalidId) {
                ++sheetCount;
            }
        }

        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            const QRectF tab = tabRect(i);
            const Entry& entry = entries.at(static_cast<std::size_t>(i));
            const bool isCurrent = i == current;
            const bool isHovered = i == hoverIndex && !isCurrent;
            const bool isTool = entry.sheetId == core::kInvalidId;

            if (isCurrent) {
                painter.setPen(QPen(QColor("#DCE0E7"), 1.0));
                painter.setBrush(QColor("#FFFFFF"));
                painter.drawRoundedRect(tab.adjusted(0.5, 1.5, -0.5, 0.5), 6.0, 6.0);
                // Crisp blue bottom indicator on the active tab.
                painter.setPen(QPen(t.selectionStroke, 2.0, Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(QPointF(tab.left() + 8.0, tab.bottom() - 0.5),
                    QPointF(tab.right() - 8.0, tab.bottom() - 0.5));
            } else if (isHovered) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor("#E8EBF0"));
                painter.drawRoundedRect(tab.adjusted(0.5, 2.0, -0.5, -1.0), 6.0, 6.0);
            }

            // Subtle divider between sheet tabs and tool page tabs.
            if (isTool && i == sheetCount && sheetCount > 0) {
                painter.setPen(QPen(QColor("#D5DAE1"), 1.0));
                painter.drawLine(QPointF(tab.left() - 2.0, 8.0), QPointF(tab.left() - 2.0, height() - 8.0));
            } else if (!isCurrent && !isHovered && i > 0 && i - 1 != current && i - 1 != hoverIndex) {
                painter.setPen(QPen(QColor("#E0E3E9"), 1.0));
                painter.drawLine(QPointF(tab.left() - 1.0, 9.0), QPointF(tab.left() - 1.0, height() - 9.0));
            }

            QFont tabFont = font();
            tabFont.setWeight(isCurrent ? QFont::DemiBold : QFont::Normal);
            painter.setFont(tabFont);
            painter.setPen(isCurrent ? t.titleText : (isTool ? QColor("#5B6576") : t.chromeText));
            painter.drawText(tab, Qt::AlignCenter, entry.title);
        }

        if (dragIndex >= 0 && dropBoundary >= 0) {
            painter.setPen(QPen(t.dropIndicator, 2.0));
            painter.drawLine(dropBoundary, 3, dropBoundary, kBarHeight - 3);
        }
    }

    void leaveEvent(QEvent* /*event*/) override
    {
        if (hoverIndex != -1) {
            hoverIndex = -1;
            update();
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (renameEntry_ >= 0) {
            finishRename(true);
        }
        if (event->button() != Qt::LeftButton) {
            return;
        }
        pressedIndex = tabAt(event->pos());
        pressPos = event->pos();
        dragIndex = -1;
        dropBoundary = -1;
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (pressedIndex < 0 || (event->buttons() & Qt::LeftButton) == 0) {
            const int hovered = tabAt(event->pos());
            if (hovered != hoverIndex) {
                hoverIndex = hovered;
                update();
            }
            return;
        }
        // Only sheet tabs reorder.
        if (entries.at(static_cast<std::size_t>(pressedIndex)).sheetId == core::kInvalidId) {
            return;
        }
        if (dragIndex < 0 && std::abs(event->pos().x() - pressPos.x()) > 8) {
            dragIndex = pressedIndex;
        }
        if (dragIndex >= 0) {
            // The drop boundary sits at the middle of the tab under the mouse.
            const int over = tabAt(event->pos());
            const int sheetCount = static_cast<int>(std::count_if(entries.begin(), entries.end(),
                [](const Entry& entry) { return entry.sheetId != core::kInvalidId; }));
            int boundary;
            if (over < 0) {
                boundary = event->pos().x();
            } else {
                const QRectF overRect = tabRect(over);
                boundary = event->pos().x() < overRect.center().x() ? static_cast<int>(overRect.left())
                                                                    : static_cast<int>(overRect.right());
            }
            dropBoundary = std::clamp(boundary, tabRect(0).left(), tabRect(sheetCount - 1).right());
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton) {
            return;
        }
        const int index = pressedIndex;
        const bool dragged = dragIndex >= 0;
        pressedIndex = -1;
        dragIndex = -1;
        dropBoundary = -1;

        if (index >= 0 && !dragged && tabAt(event->pos()) == index) {
            const Entry& entry = entries.at(static_cast<std::size_t>(index));
            if (entry.sheetId != core::kInvalidId) {
                emit bar_.sheetSelected(entry.sheetId);
            } else {
                emit bar_.toolSelected(entry.toolIndex);
            }
        } else if (dragged) {
            // Translate the boundary into an entry position among the sheets.
            int sheetPosition = 0;
            for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
                const QRectF tab = tabRect(i);
                if (entries.at(static_cast<std::size_t>(i)).sheetId == core::kInvalidId) {
                    continue;
                }
                if (tab.center().x() < dropBoundary) {
                    ++sheetPosition;
                }
            }
            emit bar_.sheetReordered(entries.at(static_cast<std::size_t>(index)).sheetId, sheetPosition);
        }
        update();
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        const int index = tabAt(event->pos());
        if (index >= 0) {
            startRename(index);
        }
    }

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        const int index = tabAt(event->pos());
        if (index < 0 || entries.at(static_cast<std::size_t>(index)).sheetId == core::kInvalidId) {
            return;
        }
        const core::EntityId sheetId = entries.at(static_cast<std::size_t>(index)).sheetId;
        QMenu menu(this);
        QAction* rename = menu.addAction(tr("重命名"));
        QAction* duplicate = menu.addAction(tr("复制工作表"));
        QAction* exportCsv = menu.addAction(tr("导出为 CSV…"));
        QAction* exportPdf = menu.addAction(tr("导出为 PDF…"));
        menu.addSeparator();
        QAction* remove = menu.addAction(tr("删除"));
        QAction* chosen = menu.exec(event->globalPos());
        if (chosen == rename) {
            startRename(index);
        } else if (chosen == duplicate) {
            emit bar_.sheetDuplicateRequested(sheetId);
        } else if (chosen == exportCsv) {
            emit bar_.sheetExportRequested(sheetId, false);
        } else if (chosen == exportPdf) {
            emit bar_.sheetExportRequested(sheetId, true);
        } else if (chosen == remove) {
            emit bar_.sheetDeleteRequested(sheetId);
        }
    }

private:
    SheetTabBar& bar_;
    QLineEdit* rename_ = nullptr;
    int renameEntry_ = -1;
};

// ---- SheetTabBar ------------------------------------------------------------------------------

SheetTabBar::SheetTabBar(app::DocumentSession& session, QStringList tools, QWidget* parent)
    : QWidget(parent)
    , session_(session)
    , tools_(std::move(tools))
{
    setObjectName("sheetTabs");

    auto* plus = new QToolButton(this);
    plus->setObjectName("newSheetButton");
    plus->setText(QStringLiteral("+"));
    plus->setToolTip(tr("新建工作表"));
    plus->setFocusPolicy(Qt::NoFocus);
    plus->setFixedSize(kPlusWidth, kBarHeight);
    connect(plus, &QToolButton::clicked, this, &SheetTabBar::newSheetRequested);

    tabs_ = new Tabs(*this);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(plus, 0, Qt::AlignTop);
    layout->addWidget(tabs_, 1);
    setFocusPolicy(Qt::NoFocus);

    reload();
}

SheetTabBar::~SheetTabBar() = default;

void SheetTabBar::reload()
{
    tabs_->entries.clear();
    for (const core::Sheet& sheet : session_.model().sheets()) {
        tabs_->entries.push_back(Tabs::Entry{QString::fromStdString(sheet.name), sheet.id, -1});
    }
    for (int i = 0; i < tools_.size(); ++i) {
        tabs_->entries.push_back(Tabs::Entry{tools_.at(i), core::kInvalidId, i});
    }
    if (tabs_->current >= static_cast<int>(tabs_->entries.size())) {
        tabs_->current = -1;
    }
    tabs_->updateGeometry();
    tabs_->update();
    updateGeometry();
}

void SheetTabBar::setCurrentSheet(core::EntityId sheetId)
{
    currentSheet_ = sheetId;
    currentTool_ = -1;
    tabs_->current = -1;
    for (std::size_t i = 0; i < tabs_->entries.size(); ++i) {
        if (tabs_->entries[i].sheetId == sheetId) {
            tabs_->current = static_cast<int>(i);
            break;
        }
    }
    tabs_->update();
}

void SheetTabBar::setCurrentTool(int toolIndex)
{
    currentTool_ = toolIndex;
    tabs_->current = -1;
    for (std::size_t i = 0; i < tabs_->entries.size(); ++i) {
        if (tabs_->entries[i].toolIndex == toolIndex && toolIndex >= 0) {
            tabs_->current = static_cast<int>(i);
            break;
        }
    }
    tabs_->update();
}

QSize SheetTabBar::sizeHint() const
{
    const QSize tabsSize = tabs_->sizeHint();
    return {kPlusWidth + tabsSize.width() + 4, kBarHeight};
}

} // namespace ousia::ui
