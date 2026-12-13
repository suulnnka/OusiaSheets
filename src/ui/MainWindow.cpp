#include "ui/MainWindow.h"

#include "app/DocumentSession.h"
#include "app/RowSort.h"
#include "app/commands/Commands.h"
#include "app/commands/ObjectCopy.h"
#include "core/util/ColumnLabel.h"
#include "core/value/ValueFormatter.h"
#include "ui/canvas/CanvasArea.h"
#include "ui/Theme.h"
#include "ui/canvas/SummaryBar.h"
#include "ui/inspector/InspectorView.h"
#include "ui/panels/ScriptLibraryView.h"
#include "ui/panels/SqlWorkbenchView.h"
#include "io/JsonCodec.h"
#include "sql/SqlQueryEngine.h"
#include "ui/services/Clipboard.h"
#include "ui/services/Export.h"
#include "ui/services/GroupCommand.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSplitter>
#include <QStatusBar>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ousia::ui {

namespace {

constexpr int kInspectorWidth = 280;
constexpr int kMinWindowWidth = 980;
constexpr int kMinWindowHeight = 600;

// The directory the file dialogs start in: the document's, else the home folder.
QString startDirectory(const app::DocumentSession& session)
{
    if (session.hasFile()) {
        return QFileInfo(QString::fromStdString(session.path())).absolutePath();
    }
    return QDir::homePath();
}

// An icon drawn with a few strokes: the application ships no icon files.
QIcon drawnIcon(const std::function<void(QPainter*, const QRectF&)>& strokes)
{
    QPixmap pixmap(48, 48);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    QPen pen(theme().handleGlyph, 3.2);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    strokes(&painter, QRectF(7, 7, 34, 34));
    return QIcon(pixmap);
}

QIcon objectIcon(const QString& kind)
{
    if (kind == "table") {
        return drawnIcon([](QPainter* p, const QRectF& r) {
            p->drawRoundedRect(r, 4, 4);
            p->drawLine(QPointF(r.left(), r.top() + r.height() / 3), QPointF(r.right(), r.top() + r.height() / 3));
            p->drawLine(QPointF(r.left() + r.width() / 3, r.top() + r.height() / 3), QPointF(r.left() + r.width() / 3, r.bottom()));
            p->drawLine(QPointF(r.left() + 2 * r.width() / 3, r.top() + r.height() / 3), QPointF(r.left() + 2 * r.width() / 3, r.bottom()));
        });
    }
    if (kind == "chart") {
        return drawnIcon([](QPainter* p, const QRectF& r) {
            const double w = r.width() / 6;
            p->drawLine(QPointF(r.left(), r.bottom()), QPointF(r.left(), r.top()));
            p->drawLine(QPointF(r.left(), r.bottom()), QPointF(r.right(), r.bottom()));
            p->drawLine(QPointF(r.left() + w, r.bottom()), QPointF(r.left() + w, r.top() + r.height() / 2));
            p->drawLine(QPointF(r.left() + 3 * w, r.bottom()), QPointF(r.left() + 3 * w, r.top() + r.height() / 4));
            p->drawLine(QPointF(r.left() + 5 * w, r.bottom()), QPointF(r.left() + 5 * w, r.top()));
        });
    }
    if (kind == "text") {
        return drawnIcon([](QPainter* p, const QRectF& r) {
            p->drawLine(QPointF(r.left(), r.top()), QPointF(r.right(), r.top()));
            p->drawLine(QPointF(r.center().x(), r.top()), QPointF(r.center().x(), r.bottom()));
            p->drawLine(QPointF(r.left(), r.bottom()), QPointF(r.right(), r.bottom()));
        });
    }
    if (kind == "shape") {
        return drawnIcon([](QPainter* p, const QRectF& r) { p->drawRoundedRect(r, 9, 9); });
    }
    if (kind == "media") {
        return drawnIcon([](QPainter* p, const QRectF& r) {
            p->drawRoundedRect(r, 4, 4);
            p->drawEllipse(QPointF(r.left() + r.width() * 0.3, r.top() + r.height() * 0.3), 3, 3);
            p->drawPolyline(QPolygonF{QPointF(r.left() + 2, r.bottom() - 9), QPointF(r.center().x() - 3, r.top() + 11),
                QPointF(r.center().x() + 6, r.bottom() - 8), QPointF(r.right() - 2, r.top() + 14)});
        });
    }
    if (kind == "functions") {
        QPixmap pixmap(48, 48);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        QFont font = theme().sans(30, QFont::Medium);
        font.setItalic(true);
        painter.setFont(font);
        painter.setPen(theme().handleGlyph);
        painter.drawText(QRectF(0, 0, 48, 48), Qt::AlignCenter, "fx");
        return QIcon(pixmap);
    }
    // The column formula: a column of a table whose strip carries the fx badge.
    if (kind == "formula") {
        return drawnIcon([](QPainter* p, const QRectF& r) {
            p->drawRoundedRect(r, 4, 4);
            p->drawLine(QPointF(r.left(), r.top() + r.height() / 3), QPointF(r.right(), r.top() + r.height() / 3));
            p->drawLine(QPointF(r.left() + r.width() / 3, r.top() + r.height() / 3), QPointF(r.left() + r.width() / 3, r.bottom()));
            p->drawLine(QPointF(r.left() + 2 * r.width() / 3, r.top() + r.height() / 3), QPointF(r.left() + 2 * r.width() / 3, r.bottom()));
            const double middle = r.left() + r.width() / 2;
            p->drawLine(QPointF(middle - r.width() / 8, r.top() + r.height() / 6), QPointF(middle + r.width() / 8, r.top() + r.height() / 6));
            p->drawLine(QPointF(middle - r.width() / 8, r.top() + r.height() / 4), QPointF(middle + r.width() / 8, r.top() + r.height() / 4));
        });
    }
    if (kind == "query") {
        return drawnIcon([](QPainter* p, const QRectF& r) {
            p->drawEllipse(QPointF(r.center().x(), r.top() + 6), r.width() / 2, 6);
            p->drawLine(QPointF(r.left(), r.top() + 6), QPointF(r.left(), r.bottom() - 6));
            p->drawLine(QPointF(r.right(), r.top() + 6), QPointF(r.right(), r.bottom() - 6));
            p->drawArc(QRectF(r.left(), r.bottom() - 18, r.width(), 12), 180 * 16, 180 * 16);
        });
    }
    // The inspector: a window with a side panel.
    return drawnIcon([](QPainter* p, const QRectF& r) {
        p->drawRoundedRect(r, 4, 4);
        p->drawLine(QPointF(r.left() + r.width() * 0.62, r.top()), QPointF(r.left() + r.width() * 0.62, r.bottom()));
    });
}

QToolButton* toolButton(const QString& text, const QIcon& icon)
{
    auto* button = new QToolButton();
    button->setText(text);
    button->setIcon(icon);
    button->setIconSize(QSize(22, 22));
    button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    button->setAutoRaise(true);
    button->setFixedSize(68, 58);
    return button;
}

bool containsIgnoreCase(std::string_view text, std::string_view needle)
{
    if (needle.empty()) {
        return true;
    }
    const auto lower = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
    return std::search(text.begin(), text.end(), needle.begin(), needle.end(), [&](char a, char b) { return lower(a) == lower(b); })
        != text.end();
}

// The dialog of "查找" (PRD section 8): lists every cell whose text contains
// what was typed; a double-click shows the cell, "全部替换" rewrites text cells.
class FindDialog : public QDialog {
public:
    FindDialog(app::DocumentSession& session, QWidget* parent)
        : QDialog(parent)
        , session_(session)
    {
        setWindowTitle("查找与替换");
        resize(520, 420);
        auto* layout = new QVBoxLayout(this);
        auto* row = new QHBoxLayout;
        find_ = new QLineEdit;
        find_->setPlaceholderText("查找内容");
        replace_ = new QLineEdit;
        replace_->setPlaceholderText("替换为（可选）");
        auto* searchButton = new QPushButton("查找");
        auto* replaceAll = new QPushButton("全部替换");
        row->addWidget(find_, 1);
        row->addWidget(replace_, 1);
        row->addWidget(searchButton);
        row->addWidget(replaceAll);
        layout->addLayout(row);
        results_ = new QListWidget;
        layout->addWidget(results_, 1);
        summary_ = new QLabel;
        layout->addWidget(summary_);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(searchButton, &QPushButton::clicked, this, [this] { search(); });
        connect(find_, &QLineEdit::returnPressed, this, [this] { search(); });
        connect(replaceAll, &QPushButton::clicked, this, &FindDialog::replace);
        connect(results_, &QListWidget::itemDoubleClicked, this, &FindDialog::showResult);
        find_->setFocus();
    }

    // A result the user picked.
    struct Target {
        core::EntityId tableId = core::kInvalidId;
        int row = 0;
        int col = 0;
    };
    std::optional<Target> takePendingTarget()
    {
        const std::optional<Target> target = pending_;
        pending_.reset();
        return target;
    }

private:
    void search()
    {
        const std::string needle = find_->text().toStdString();
        results_->clear();
        matches_.clear();
        if (needle.empty()) {
            summary_->setText("输入要查找的文字");
            return;
        }
        const core::DocumentModel& model = session_.model();
        const core::FormatContext context{0, model.settings().defaultCurrency};
        for (const core::Sheet& sheet : model.sheets()) {
            for (const auto& object : sheet.objects) {
                const auto* table = dynamic_cast<const core::Table*>(object.get());
                if (table == nullptr) {
                    continue;
                }
                for (int row = 0; row < table->rowCount(); ++row) {
                    for (int col = 0; col < table->colCount(); ++col) {
                        const core::Cell* cell = table->cell(table->rowIdAt(row), table->colIdAt(col));
                        if (cell == nullptr || cell->value.isEmpty()) {
                            continue;
                        }
                        const core::CellFormat* format = model.formats().find(cell->formatId);
                        const std::string text = core::ValueFormatter::text(cell->value, format != nullptr ? *format : core::CellFormat{}, context);
                        if (!containsIgnoreCase(text, needle)) {
                            continue;
                        }
                        // What a column formula computes is found like any
                        // value, but replaced only through the formula.
                        const bool computed = table->isComputed(row, col);
                        const Target target{table->id(), row, col};
                        const core::CellKey key{table->id(), table->rowIdAt(row), table->colIdAt(col)};
                        matches_.push_back(Match{target, QString::fromStdString(text), computed, key});
                        auto* item = new QListWidgetItem(QString("%1 :: %2  %3%4   %5")
                                .arg(QString::fromStdString(sheet.name), QString::fromStdString(table->name()),
                                    QString::fromStdString(core::columnLabel(col)), QString::number(row + 1),
                                    QString::fromStdString(text)),
                            results_);
                        item->setData(Qt::UserRole, static_cast<qlonglong>(matches_.size() - 1));
                        item->setToolTip(computed ? "公式列的计算结果（不会被替换）" : "");
                    }
                }
            }
        }
        summary_->setText(matches_.empty() ? "没有找到" : QString("找到 %1 处（双击跳转）").arg(matches_.size()));
        if (results_->count() > 0) {
            results_->setCurrentRow(0);
        }
    }

    void replace()
    {
        if (find_->text().isEmpty()) {
            return;
        }
        search();
        const std::string needle = find_->text().toStdString();
        const std::string replacement = replace_->text().toStdString();
        std::vector<std::pair<core::CellKey, core::CellValue>> cells;
        for (const auto& match : matches_) {
            if (match.computed || !match.text.contains(find_->text(), Qt::CaseInsensitive)) {
                continue; // a formula column keeps what its formula computes
            }
            QString text = match.text;
            text.replace(find_->text(), QString::fromStdString(replacement), Qt::CaseInsensitive);
            cells.push_back({match.key, core::CellValue::text(text.toStdString())});
        }
        if (cells.empty()) {
            summary_->setText("没有可替换的文本单元格");
            return;
        }
        if (session_.execute(std::make_unique<app::EditCellsCommand>(std::move(cells)))) {
            summary_->setText(QString("已替换 %1 处").arg(cells.size()));
            search();
        }
    }

    void showResult(QListWidgetItem* item)
    {
        const int index = item->data(Qt::UserRole).toInt();
        if (index >= 0 && static_cast<std::size_t>(index) < matches_.size()) {
            pending_ = matches_[static_cast<std::size_t>(index)].target;
            accept();
        }
    }

    struct Match {
        Target target;
        QString text;
        // The value is what a column formula computes.
        bool computed = false;
        core::CellKey key;
    };

    app::DocumentSession& session_;
    QLineEdit* find_ = nullptr;
    QLineEdit* replace_ = nullptr;
    QListWidget* results_ = nullptr;
    QLabel* summary_ = nullptr;
    std::vector<Match> matches_;
    std::optional<Target> pending_;
};

} // namespace

// ---------------------------------------------------------------------------------------------
// MainWindow
// ---------------------------------------------------------------------------------------------

MainWindow::MainWindow(app::DocumentSession& session, QWidget* parent)
    : QMainWindow(parent)
    , session_(session)
{
    setMinimumSize(kMinWindowWidth, kMinWindowHeight);
    resize(1440, 900);

    splitter_ = new QSplitter(Qt::Horizontal, this);
    canvas_ = new CanvasArea(session_, splitter_);
    scriptLibrary_ = new ScriptLibraryView(session_, splitter_);
    sqlWorkbench_ = new SqlWorkbenchView(session_, splitter_);
    canvas_->addToolPage("JS 函数库", scriptLibrary_);
    canvas_->addToolPage("SQL 查询", sqlWorkbench_);

    inspectorPane_ = new QWidget(splitter_);
    auto* inspectorLayout = new QVBoxLayout(inspectorPane_);
    inspectorLayout->setContentsMargins(0, 0, 0, 0);
    inspector_ = new InspectorView(session_, inspectorPane_);
    inspectorLayout->addWidget(inspector_);
    splitter_->addWidget(canvas_);
    splitter_->addWidget(inspectorPane_);
    splitter_->setStretchFactor(0, 1);
    splitter_->setStretchFactor(1, 0);
    splitter_->setCollapsible(1, false);
    inspectorPane_->setMinimumWidth(240);
    inspectorPane_->setMaximumWidth(440);
    splitter_->setSizes({1100, kInspectorWidth});
    setCentralWidget(splitter_);

    summary_ = new SummaryBar(session_, this);
    setStatusBar(summary_);
    clipboard_ = new ClipboardService(session_, QApplication::clipboard(), this);

    buildMenus();
    buildToolBar();
    wireSession();

    const auto& sheets = session_.model().sheets();
    const core::EntityId active = session_.model().settings().activeSheetId;
    canvas_->showSheet(session_.model().sheetById(active) != nullptr ? active : (sheets.empty() ? core::kInvalidId : sheets.front().id));
    updateTitle();
    updateActions();
}

MainWindow::~MainWindow()
{
    // The widgets go with the window and still signal while they are torn
    // down; nothing of theirs may reach this object once its destructor ran.
    for (QObject* child : findChildren<QObject*>()) {
        child->disconnect(this);
    }
}

bool MainWindow::isInspectorShown() const
{
    return inspectorPane_ != nullptr && inspectorPane_->isVisible();
}

void MainWindow::setInspectorShown(bool shown)
{
    if (inspectorPane_ == nullptr || inspectorPane_->isHidden() == !shown) {
        return;
    }
    inspectorPane_->setVisible(shown);
    if (shown) {
        // Back to its usual width after the user dragged the splitter.
        QList<int> sizes = splitter_->sizes();
        if (sizes.size() == 2 && (sizes[1] < 240 || sizes[1] > 440)) {
            sizes[1] = kInspectorWidth;
            splitter_->setSizes(sizes);
        }
    }
    if (QAction* toggle = actions_.value("toggleInspector")) {
        toggle->setChecked(shown);
    }
}

QAction* MainWindow::action(const QString& name) const
{
    return actions_.value(name, nullptr);
}

QAction* MainWindow::addMenuAction(QMenu* menu, const QString& name, const QString& text, const QKeySequence& shortcut,
    bool checkable)
{
    auto* action = new QAction(text, this);
    action->setObjectName(name);
    if (!shortcut.isEmpty()) {
        action->setShortcut(shortcut);
    }
    action->setCheckable(checkable);
    menu->addAction(action);
    actions_.insert(name, action);
    return action;
}

void MainWindow::buildMenus()
{
    QMenu* file = menuBar()->addMenu("文件(&F)");
    connect(addMenuAction(file, "new", "新建", QKeySequence("Ctrl+N")), &QAction::triggered, this, &MainWindow::newDocument);
    connect(addMenuAction(file, "open", "打开…", QKeySequence("Ctrl+O")), &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, "打开文稿", startDirectory(session_), "OusiaSheets 文稿 (*.ousia)");
        if (!path.isEmpty()) {
            openFile(path.toStdString());
        }
    });
    connect(addMenuAction(file, "save", "存储", QKeySequence("Ctrl+S")), &QAction::triggered, this, &MainWindow::saveDocument);
    connect(addMenuAction(file, "saveAs", "存储为…", QKeySequence("Ctrl+Shift+S")), &QAction::triggered, this,
        &MainWindow::saveDocumentAs);
    connect(addMenuAction(file, "reload", "复原到已存储版本"), &QAction::triggered, this, [this] {
        if (!session_.hasFile()) {
            showMessages("文稿还没有存储过，没有可复原的版本");
            return;
        }
        if (QMessageBox::question(this, "复原文稿", "放弃未存储的更改，重新读取上一次存储的版本？") != QMessageBox::Yes) {
            return;
        }
        std::string error;
        if (!session_.reload(&error)) {
            showMessages(QString::fromStdString(error));
        }
    });
    file->addSeparator();
    QMenu* exportMenu = file->addMenu("导出");
    connect(addMenuAction(exportMenu, "exportCsv", "表格为 CSV…"), &QAction::triggered, this, [this] { exportTableWithDialog(true); });
    connect(addMenuAction(exportMenu, "exportJson", "表格为 JSON…"), &QAction::triggered, this, [this] { exportTableWithDialog(false); });
    connect(addMenuAction(exportMenu, "exportDocumentJson", "文稿为 JSON…"), &QAction::triggered, this, [this] {
        exportWithDialog([this](const std::string& path, std::string* error) { return exportDocumentJson(path, error); },
            "导出文稿为 JSON", "JSON 文件 (*.json)", ".json");
    });
    exportMenu->addSeparator();
    connect(addMenuAction(exportMenu, "exportPdf", "工作表为 PDF…"), &QAction::triggered, this, [this] {
        exportWithDialog([this](const std::string& path, std::string* error) { return exportPdf(path, error); }, "导出工作表为 PDF",
            "PDF 文件 (*.pdf)", ".pdf");
    });
    connect(addMenuAction(exportMenu, "exportPng", "工作表为 PNG…"), &QAction::triggered, this, [this] {
        exportWithDialog([this](const std::string& path, std::string* error) { return exportPng(path, error); }, "导出工作表为 PNG",
            "PNG 图片 (*.png)", ".png");
    });
    connect(addMenuAction(exportMenu, "exportSvg", "工作表为 SVG…"), &QAction::triggered, this, [this] {
        exportWithDialog([this](const std::string& path, std::string* error) { return exportSvg(path, error); }, "导出工作表为 SVG",
            "SVG 矢量图 (*.svg)", ".svg");
    });
    QMenu* importMenu = file->addMenu("导入");
    connect(addMenuAction(importMenu, "importFile", "CSV / TSV 文件为表格…"), &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, "导入 CSV 或 TSV", QDir::homePath(),
            "表格文件 (*.csv *.tsv *.txt);;所有文件 (*)");
        if (!path.isEmpty()) {
            std::string error;
            if (!importFromFile(path.toStdString(), &error)) {
                showMessages("导入失败：" + QString::fromStdString(error));
            }
        }
    });
    connect(addMenuAction(importMenu, "importJson", "JSON 文件为表格…"), &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, "导入 JSON", QDir::homePath(), "JSON 文件 (*.json)");
        if (!path.isEmpty()) {
            std::string error;
            if (!importFromFile(path.toStdString(), &error)) {
                showMessages("导入失败：" + QString::fromStdString(error));
            }
        }
    });
    file->addSeparator();
    connect(addMenuAction(file, "quit", "退出", QKeySequence("Ctrl+Q")), &QAction::triggered, this, &QWidget::close);

    QMenu* edit = menuBar()->addMenu("编辑(&E)");
    connect(addMenuAction(edit, "undo", "撤销", QKeySequence("Ctrl+Z")), &QAction::triggered, this, [this] { session_.undo(); });
    QAction* redo = addMenuAction(edit, "redo", "重做", QKeySequence("Ctrl+Y"));
    redo->setShortcuts({QKeySequence("Ctrl+Y"), QKeySequence("Ctrl+Shift+Z")});
    connect(redo, &QAction::triggered, this, [this] { session_.redo(); });
    edit->addSeparator();
    connect(addMenuAction(edit, "cut", "剪切", QKeySequence("Ctrl+X")), &QAction::triggered, this, [this] { copySelection(true); });
    connect(addMenuAction(edit, "copy", "拷贝", QKeySequence("Ctrl+C")), &QAction::triggered, this, [this] { copySelection(false); });
    connect(addMenuAction(edit, "paste", "粘贴", QKeySequence("Ctrl+V")), &QAction::triggered, this, &MainWindow::pasteClipboard);
    connect(addMenuAction(edit, "delete", "删除", QKeySequence("Delete")), &QAction::triggered, this, [this] {
        canvas_->finishEditing(false);
        canvas_->deleteSelection();
    });
    connect(addMenuAction(edit, "selectAll", "全选", QKeySequence("Ctrl+A")), &QAction::triggered, canvas_, &CanvasArea::selectAll);
    edit->addSeparator();
    connect(addMenuAction(edit, "mergeCells", "合并单元格"), &QAction::triggered, canvas_, &CanvasArea::mergeSelection);
    connect(addMenuAction(edit, "unmergeCells", "取消合并单元格"), &QAction::triggered, canvas_, &CanvasArea::unmergeSelection);
    connect(addMenuAction(edit, "find", "查找与替换…", QKeySequence("Ctrl+F")), &QAction::triggered, this, &MainWindow::openFindDialog);
    edit->addSeparator();
    connect(addMenuAction(edit, "bold", "加粗", QKeySequence("Ctrl+B"), true), &QAction::triggered, this, [this] {
        toggleStyle([](core::CellStyle& style) { style.bold = !style.bold; });
    });
    connect(addMenuAction(edit, "italic", "斜体", QKeySequence("Ctrl+I"), true), &QAction::triggered, this, [this] {
        toggleStyle([](core::CellStyle& style) { style.italic = !style.italic; });
    });
    connect(addMenuAction(edit, "underline", "下划线", QKeySequence("Ctrl+U"), true), &QAction::triggered, this, [this] {
        toggleStyle([](core::CellStyle& style) { style.underline = !style.underline; });
    });

    QMenu* insert = menuBar()->addMenu("插入(&I)");
    connect(addMenuAction(insert, "insertTable", "表格"), &QAction::triggered, this, &MainWindow::insertTable);
    connect(addMenuAction(insert, "insertChart", "图表"), &QAction::triggered, this, &MainWindow::insertChart);
    connect(addMenuAction(insert, "insertText", "文本框"), &QAction::triggered, this, &MainWindow::insertText);
    QMenu* shapes = insert->addMenu("形状");
    const std::pair<const char*, const char*> kinds[]{
        {"rect", "矩形"}, {"rounded_rect", "圆角矩形"}, {"ellipse", "椭圆"}, {"triangle", "三角形"},
        {"diamond", "菱形"}, {"arrow", "箭头"}, {"line", "线条"}, {"star", "星形"},
    };
    for (const auto& [kind, text] : kinds) {
        connect(addMenuAction(shapes, QString("insertShape:%1").arg(kind), text), &QAction::triggered, this,
            [this, kind = std::string(kind)] { insertShape(QString::fromStdString(kind)); });
    }
    connect(addMenuAction(insert, "insertImage", "图片…"), &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, "插入图片", QDir::homePath(),
            "图片 (*.png *.jpg *.jpeg *.gif *.bmp *.webp *.svg);;所有文件 (*)");
        if (!path.isEmpty()) {
            std::string error;
            if (insertImageFile(path.toStdString(), canvas_->freePosition(QSizeF(320, 240)), &error) == core::kInvalidId) {
                showMessages("无法插入图片：" + QString::fromStdString(error));
            }
        }
    });
    connect(addMenuAction(insert, "insertQueryTable", "SQL 查询表"), &QAction::triggered, this, &MainWindow::insertQueryTable);

    QMenu* table = menuBar()->addMenu("表格(&T)");
    connect(addMenuAction(table, "insertRowsAbove", "在上方插入行", QKeySequence("Alt+Up")), &QAction::triggered, this, [this] { insertRows(true); });
    connect(addMenuAction(table, "insertRowsBelow", "在下方插入行", QKeySequence("Alt+Down")), &QAction::triggered, this, [this] { insertRows(false); });
    connect(addMenuAction(table, "insertColsLeft", "在左侧插入列", QKeySequence("Alt+Left")), &QAction::triggered, this, [this] { insertColumns(true); });
    connect(addMenuAction(table, "insertColsRight", "在右侧插入列", QKeySequence("Alt+Right")), &QAction::triggered, this, [this] { insertColumns(false); });
    table->addSeparator();
    connect(addMenuAction(table, "deleteRows", "删除所选行"), &QAction::triggered, this, [this] { deleteAxis(true); });
    connect(addMenuAction(table, "deleteCols", "删除所选列"), &QAction::triggered, this, [this] { deleteAxis(false); });
    table->addSeparator();
    connect(addMenuAction(table, "hideRows", "隐藏所选行"), &QAction::triggered, this, [this] { setAxisHidden(true); });
    connect(addMenuAction(table, "hideCols", "隐藏所选列"), &QAction::triggered, this, [this] { setAxisHidden(false); });
    connect(addMenuAction(table, "showRows", "显示所有隐藏的行"), &QAction::triggered, this, [this] { showHiddenAxis(true); });
    connect(addMenuAction(table, "showCols", "显示所有隐藏的列"), &QAction::triggered, this, [this] { showHiddenAxis(false); });
    table->addSeparator();
    connect(addMenuAction(table, "sortAscending", "按所选列升序排列"), &QAction::triggered, this, [this] { sortByColumn(false); });
    connect(addMenuAction(table, "sortDescending", "按所选列降序排列"), &QAction::triggered, this, [this] { sortByColumn(true); });
    table->addSeparator();
    connect(addMenuAction(table, "toHeaderRows", "将所选行转为标题行"), &QAction::triggered, this, [this] { convertRowsToBand("header"); });
    connect(addMenuAction(table, "toFooterRows", "将所选行转为表尾行"), &QAction::triggered, this, [this] { convertRowsToBand("footer"); });
    connect(addMenuAction(table, "toBodyRows", "将所选行转为正文行"), &QAction::triggered, this, [this] { convertRowsToBand("body"); });
    table->addSeparator();
    // A formula is a property of the column (doc 04 section 2.1).
    connect(addMenuAction(table, "editColumnFormula", "设置 / 编辑所选列的公式…"), &QAction::triggered, this,
        &MainWindow::editSelectedColumnFormula);
    connect(addMenuAction(table, "clearColumnFormula", "清除所选列的公式（转为普通数据列）"), &QAction::triggered, this,
        &MainWindow::clearSelectedColumnFormula);

    QMenu* sheet = menuBar()->addMenu("工作表(&S)");
    connect(addMenuAction(sheet, "newSheet", "新建工作表"), &QAction::triggered, this, &MainWindow::addSheet);
    connect(addMenuAction(sheet, "renameSheet", "重新命名工作表…"), &QAction::triggered, this, &MainWindow::renameSheet);
    connect(addMenuAction(sheet, "duplicateSheet", "复制工作表"), &QAction::triggered, this, [this] { duplicateSheet(canvas_->currentSheet()); });
    connect(addMenuAction(sheet, "deleteSheet", "删除工作表…"), &QAction::triggered, this, [this] { deleteSheet(canvas_->currentSheet()); });
    sheet->addSeparator();
    connect(addMenuAction(sheet, "exportSheetCsv", "导出工作表为 CSV…"), &QAction::triggered, this, [this] { exportSheetCsv(); });

    QMenu* arrange = menuBar()->addMenu("对象(&O)");
    connect(addMenuAction(arrange, "bringToFront", "置于最前"), &QAction::triggered, this, [this] { restackObjects("bringToFront"); });
    connect(addMenuAction(arrange, "sendToBack", "置于最后"), &QAction::triggered, this, [this] { restackObjects("sendToBack"); });
    arrange->addSeparator();
    connect(addMenuAction(arrange, "bringForward", "上移一层"), &QAction::triggered, this, [this] { restackObjects("bringForward"); });
    connect(addMenuAction(arrange, "sendBackward", "下移一层"), &QAction::triggered, this, [this] { restackObjects("sendBackward"); });
    arrange->addSeparator();
    connect(addMenuAction(arrange, "lockObjects", "锁定"), &QAction::triggered, this, [this] { setObjectsLocked(true); });
    connect(addMenuAction(arrange, "unlockObjects", "解锁"), &QAction::triggered, this, [this] { setObjectsLocked(false); });
    arrange->addSeparator();
    connect(addMenuAction(arrange, "duplicateObjects", "制作副本"), &QAction::triggered, this, &MainWindow::duplicateObjects);
    actions_.value("duplicateObjects")->setShortcut(QKeySequence("Ctrl+D"));

    QMenu* view = menuBar()->addMenu("显示(&V)");
    QAction* zoomIn = addMenuAction(view, "zoomIn", "放大", QKeySequence("Ctrl++"));
    zoomIn->setShortcuts({QKeySequence("Ctrl++"), QKeySequence("Ctrl+="), QKeySequence("Ctrl+Shift++")});
    connect(zoomIn, &QAction::triggered, canvas_, &CanvasArea::zoomIn);
    connect(addMenuAction(view, "zoomOut", "缩小", QKeySequence("Ctrl+-")), &QAction::triggered, canvas_, &CanvasArea::zoomOut);
    connect(addMenuAction(view, "zoomFit", "缩放以适应内容", QKeySequence("Ctrl+0")), &QAction::triggered, canvas_, &CanvasArea::zoomToFit);
    view->addSeparator();
    connect(addMenuAction(view, "toggleInspector", "显示检查器", QKeySequence("Ctrl+Alt+I"), true), &QAction::toggled, this,
        &MainWindow::setInspectorShown);
    connect(addMenuAction(view, "scriptLibrary", "JS 函数库", QKeySequence("Ctrl+Shift+J"), true), &QAction::triggered, this,
        &MainWindow::showScriptLibrary);
    connect(addMenuAction(view, "sqlWorkbench", "SQL 查询工作台", QKeySequence("Ctrl+Shift+Q"), true), &QAction::triggered, this,
        &MainWindow::showSqlWorkbench);
    view->addSeparator();
    connect(addMenuAction(view, "recalculateNow", "立即重新计算"), &QAction::triggered, this, [this] { session_.recalculateAll(); });

    QMenu* help = menuBar()->addMenu("帮助(&H)");
    connect(addMenuAction(help, "shortcuts", "键盘快捷键"), &QAction::triggered, this, &MainWindow::showShortcuts);
    connect(addMenuAction(help, "about", "关于 OusiaSheets"), &QAction::triggered, this, &MainWindow::showAbout);
}

void MainWindow::buildToolBar()
{
    auto* bar = addToolBar("工具栏");
    bar->setObjectName("toolbar");
    bar->setMovable(false);
    bar->setFloatable(false);
    bar->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    bar->setIconSize(QSize(22, 22));

    zoomBox_ = new QComboBox(bar);
    zoomBox_->setEditable(true);
    zoomBox_->setInsertPolicy(QComboBox::NoInsert);
    zoomBox_->setCompleter(nullptr);
    zoomBox_->setFixedSize(86, 28);
    zoomBox_->setToolTip("缩放");
    for (const int percent : {25, 50, 75, 100, 125, 150, 200, 300, 400}) {
        zoomBox_->addItem(QString("%1%").arg(percent), percent);
    }
    zoomBox_->setCurrentText("100%");
    bar->addWidget(zoomBox_);
    connect(zoomBox_, &QComboBox::activated, this, [this](int) {
        if (updatingZoom_) {
            return;
        }
        bool ok = false;
        const int percent = zoomBox_->currentText().remove('%').simplified().toInt(&ok);
        if (ok && percent >= 25 && percent <= 400) {
            canvas_->setZoomPercent(percent);
        } else {
            zoomBox_->setCurrentText(QString("%1%").arg(canvas_->zoomPercent()));
        }
    });

    auto* spacer = new QWidget(bar);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    bar->addWidget(spacer);

    const auto addButton = [&](const QString& text, const QString& icon, const char* actionName, const QString& tooltip) {
        auto* button = toolButton(text, objectIcon(icon));
        button->setToolTip(tooltip);
        bar->addWidget(button);
        connect(button, &QToolButton::clicked, this, [this, actionName = QString(actionName)] {
            if (QAction* found = actions_.value(actionName)) {
                found->trigger();
            }
        });
        return button;
    };
    addButton("表格", "table", "insertTable", "插入表格");
    addButton("图表", "chart", "insertChart", "插入图表");
    addButton("文本", "text", "insertText", "插入文本框");
    auto* shape = addButton("形状", "shape", "insertShape:rect", "插入矩形；点击并按住可选择其他形状");
    shape->setPopupMode(QToolButton::DelayedPopup);
    auto* shapeMenu = new QMenu(shape);
    const std::pair<const char*, const char*> kinds[]{
        {"rect", "矩形"}, {"rounded_rect", "圆角矩形"}, {"ellipse", "椭圆"}, {"triangle", "三角形"},
        {"diamond", "菱形"}, {"arrow", "箭头"}, {"line", "线条"}, {"star", "星形"},
    };
    for (const auto& [kind, text] : kinds) {
        shapeMenu->addAction(QString::fromUtf8(text), this, [this, kind = QString(kind)] { insertShape(kind); });
    }
    shape->setMenu(shapeMenu);
    addButton("媒体", "media", "insertImage", "插入图片");
    addButton("公式", "formula", "editColumnFormula", "编辑当前列的列公式（公式属于整列）");
    addButton("函数", "functions", "scriptLibrary", "JS 函数库 (Ctrl+Shift+J)");

    auto* rightSpacer = new QWidget(bar);
    rightSpacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    bar->addWidget(rightSpacer);

    auto* inspectorButton = toolButton("检查器", objectIcon("inspector"));
    inspectorButton->setCheckable(true);
    inspectorButton->setToolTip("显示或隐藏检查器 (Ctrl+Alt+I)");
    inspectorButton->setChecked(true);
    bar->addWidget(inspectorButton);
    connect(inspectorButton, &QToolButton::toggled, this, &MainWindow::setInspectorShown);
    // The menu entry and the toolbar button show the same state.
    connect(actions_.value("toggleInspector"), &QAction::toggled, inspectorButton, &QToolButton::setChecked);
}

void MainWindow::wireSession()
{
    connect(&session_, &app::DocumentSession::messageRaised, this, &MainWindow::showMessages);
    connect(&session_, &app::DocumentSession::undoChanged, this, [this] { updateActions(); });
    connect(&session_, &app::DocumentSession::saveNeededChanged, this, &MainWindow::updateTitle);
    connect(&session_, &app::DocumentSession::documentReplaced, this, [this] {
        canvas_->finishEditing(false);
        updateTitle();
        updateActions();
    });

    connect(canvas_, &CanvasArea::selectionChanged, inspector_, &InspectorView::setSelection);
    connect(canvas_, &CanvasArea::selectionChanged, summary_, &SummaryBar::setSelection);
    connect(canvas_, &CanvasArea::selectionChanged, this, [this] { updateActions(); });
    connect(canvas_, &CanvasArea::messageRaised, this, &MainWindow::showMessages);
    connect(canvas_, &CanvasArea::zoomChanged, this, [this](int percent) {
        updatingZoom_ = true;
        zoomBox_->setCurrentText(QString("%1%").arg(percent));
        updatingZoom_ = false;
        if (summary_ != nullptr) {
            summary_->setZoomPercent(percent);
        }
    });
    connect(canvas_, &CanvasArea::editStateChanged, this, [this](bool editing) {
        editing_ = editing;
        updateActions();
    });
    connect(canvas_, &CanvasArea::toolShown, this, [this](int index) {
        if (QAction* library = actions_.value("scriptLibrary")) {
            library->setChecked(index == 0);
        }
        if (QAction* sql = actions_.value("sqlWorkbench")) {
            sql->setChecked(index == 1);
        }
        updateActions();
    });
    connect(canvas_, &CanvasArea::currentSheetChanged, this, [this](core::EntityId sheetId) {
        if (sheetId != core::kInvalidId) {
            lastSheet_ = sheetId;
            session_.setActiveSheet(sheetId);
        }
    });
    connect(canvas_, &CanvasArea::sheetRenamed, this, [this](core::EntityId sheetId, const QString& name) {
        session_.execute(std::make_unique<app::RenameSheetCommand>(sheetId, name.toStdString()));
    });
    connect(canvas_, &CanvasArea::sheetDeleteRequested, this, [this](core::EntityId sheetId) { deleteSheet(sheetId); });
    connect(canvas_, &CanvasArea::sheetDuplicateRequested, this, [this](core::EntityId sheetId) { duplicateSheet(sheetId); });
    connect(canvas_, &CanvasArea::sheetExportRequested, this, [this](core::EntityId sheetId, bool asPdf) {
        if (asPdf) {
            canvas_->showSheet(sheetId);
            exportWithDialog([this](const std::string& path, std::string* error) { return exportPdf(path, error); }, "导出工作表为 PDF",
                "PDF 文件 (*.pdf)", ".pdf");
        } else {
            exportSheetCsv(sheetId);
        }
    });
    connect(canvas_, &CanvasArea::newSheetRequested, this, &MainWindow::addSheet);
    connect(canvas_, &CanvasArea::contextMenuRequested, this, &MainWindow::showCanvasContextMenu);

    connect(inspector_, &InspectorView::selectionRequested, canvas_, qOverload<const SelectionState&>(&CanvasArea::setSelection));
    connect(inspector_, &InspectorView::focusRequested, canvas_, &CanvasArea::focusObject);
    // The inspector edits the formula of a column in the canvas's floating editor.
    connect(inspector_, &InspectorView::columnFormulaRequested, this, [this](core::EntityId tableId, int col) {
        canvas_->finishEditing(false);
        canvas_->editColumnFormula(tableId, col);
    });
    connect(inspector_, &InspectorView::scriptLibraryRequested, this, &MainWindow::showScriptLibrary);
    connect(inspector_, &InspectorView::sqlWorkbenchRequested, this, &MainWindow::showSqlWorkbench);

    connect(&session_, &app::DocumentSession::documentChanged, summary_, &SummaryBar::documentChanged);
    connect(&session_, &app::DocumentSession::documentChanged, inspector_, &InspectorView::documentChanged);
    connect(&session_, &app::DocumentSession::documentChanged, scriptLibrary_, &ScriptLibraryView::documentChanged);
    connect(&session_, &app::DocumentSession::recalculationChanged, summary_, &SummaryBar::setRecalculating);
    connect(summary_, &SummaryBar::zoomChangeRequested, canvas_, &CanvasArea::setZoomPercent);

    connect(scriptLibrary_, &ScriptLibraryView::cellRequested, this, [this](core::EntityId tableId, int row, int col) {
        canvas_->focusCell(tableId, row, col);
    });
    connect(scriptLibrary_, &ScriptLibraryView::messageRaised, this, &MainWindow::showMessages);
    connect(sqlWorkbench_, &SqlWorkbenchView::objectRequested, canvas_, &CanvasArea::focusObject);
    connect(sqlWorkbench_, &SqlWorkbenchView::messageRaised, this, &MainWindow::showMessages);

    connect(clipboard_, &ClipboardService::failed, this, &MainWindow::showMessages);
}

void MainWindow::updateTitle()
{
    const bool hasFile = session_.hasFile();
    QString title = "OusiaSheets";
    if (hasFile || session_.needsSave()) {
        title += " — " + QString::fromStdString(session_.displayTitle());
        title += hasFile ? " — 已存储" : " — 未存储";
    }
    setWindowTitle(title);
}

void MainWindow::updateActions()
{
    const SelectionState& selection = canvas_->selection();
    const bool sheetShown = canvas_->currentSheet() != core::kInvalidId;
    const bool tableFocus = selection.hasTableFocus();
    const bool cells = selection.isCellSelection();
    const core::Table* table = tableFocus ? session_.model().tableById(selection.activeTable) : nullptr;

    if (QAction* undo = actions_.value("undo")) {
        undo->setEnabled(session_.canUndo());
        undo->setText(session_.canUndo() ? "撤销 " + QString::fromStdString(session_.undoLabel()) : "撤销");
    }
    if (QAction* redo = actions_.value("redo")) {
        redo->setEnabled(session_.canRedo());
        redo->setText(session_.canRedo() ? "重做 " + QString::fromStdString(session_.redoLabel()) : "重做");
    }
    actions_.value("cut")->setEnabled(cells && table != nullptr);
    actions_.value("copy")->setEnabled(cells);
    actions_.value("paste")->setEnabled(sheetShown);
    actions_.value("delete")->setEnabled(cells || !selection.objects.empty());
    actions_.value("selectAll")->setEnabled(tableFocus);
    actions_.value("mergeCells")->setEnabled(cells && table != nullptr && !selection.cells->isSingleCell());
    actions_.value("unmergeCells")->setEnabled(cells && table != nullptr);
    actions_.value("find")->setEnabled(true);
    for (const char* name : {"bold", "italic", "underline"}) {
        actions_.value(name)->setEnabled(cells && table != nullptr && !editing_);
    }
    for (const char* name : {"insertTable", "insertChart", "insertText", "insertImage", "insertQueryTable", "exportCsv",
             "exportJson", "exportPdf", "exportPng", "exportSvg", "recalculateNow"}) {
        if (QAction* found = actions_.value(name)) {
            found->setEnabled(sheetShown);
        }
    }
    for (auto it = actions_.cbegin(); it != actions_.cend(); ++it) {
        if (it.key().startsWith("insertShape:")) {
            it.value()->setEnabled(sheetShown);
        }
    }
    const bool axis = cells && table != nullptr;
    actions_.value("insertRowsAbove")->setEnabled(axis);
    actions_.value("insertRowsBelow")->setEnabled(axis);
    actions_.value("insertColsLeft")->setEnabled(axis);
    actions_.value("insertColsRight")->setEnabled(axis);
    actions_.value("deleteRows")->setEnabled(axis);
    actions_.value("deleteCols")->setEnabled(axis);
    const bool wholeRows = axis && selection.cells->col1 == 0 && selection.cells->col2 == table->colCount() - 1;
    actions_.value("hideRows")->setEnabled(axis);
    actions_.value("hideCols")->setEnabled(axis);
    // Showing again needs something hidden: hidden rows leave the selection,
    // so the command cannot work on the selected rows alone.
    const auto anyHidden = [table](bool rows) {
        for (int position = 0; position < (rows ? table->rowCount() : table->colCount()); ++position) {
            if (rows ? table->isRowHidden(position) : table->isColHidden(position)) {
                return true;
            }
        }
        return false;
    };
    actions_.value("showRows")->setEnabled(axis && anyHidden(true));
    actions_.value("showCols")->setEnabled(axis && anyHidden(false));
    actions_.value("sortAscending")->setEnabled(axis && selection.cells->colCount() == 1);
    actions_.value("sortDescending")->setEnabled(axis && selection.cells->colCount() == 1);
    const bool bandable = axis && table->rowCount() > 1;
    actions_.value("toHeaderRows")->setEnabled(bandable && wholeRows);
    actions_.value("toFooterRows")->setEnabled(bandable && wholeRows);
    actions_.value("toBodyRows")->setEnabled(bandable && wholeRows);
    // A column formula belongs to one column: the selected one, or the one
    // of the current cell; clearing needs a formula to clear.
    const int formulaColumn = axis && selection.cells->colCount() == 1 ? selection.cells->normalized().col1 : -1;
    actions_.value("editColumnFormula")->setEnabled(formulaColumn >= 0 && formulaColumn < table->colCount() && !editing_);
    actions_.value("clearColumnFormula")->setEnabled(
        formulaColumn >= 0 && formulaColumn < table->colCount() && table->isFormulaColumn(formulaColumn) && !editing_);

    // Sheets, and objects (the table of the selected cells counts as one).
    for (const char* name : {"newSheet", "renameSheet", "duplicateSheet", "exportSheetCsv"}) {
        if (QAction* found = actions_.value(name)) {
            found->setEnabled(sheetShown);
        }
    }
    actions_.value("deleteSheet")->setEnabled(sheetShown && session_.model().sheets().size() > 1);
    const bool objectTarget = sheetShown && (!selection.objects.empty() || (cells && table != nullptr));
    for (const char* name : {"bringToFront", "sendToBack", "bringForward", "sendBackward", "lockObjects", "unlockObjects",
             "duplicateObjects"}) {
        actions_.value(name)->setEnabled(objectTarget);
    }

    // The style toggles show the current cell.
    const bool styleable = cells && table != nullptr;
    const core::CellStyle style = styleable ? effectiveStyle(*table, selection.currentRow, selection.currentCol) : core::CellStyle{};
    actions_.value("bold")->setChecked(styleable && style.bold);
    actions_.value("italic")->setChecked(styleable && style.italic);
    actions_.value("underline")->setChecked(styleable && style.underline);
    if (QAction* toggle = actions_.value("toggleInspector")) {
        toggle->setChecked(isInspectorShown());
    }
}

void MainWindow::showMessages(const QString& text)
{
    statusBar()->showMessage(text, 8000);
    emit messageRaised(text);
}

// ---------------------------------------------------------------------------------------------
// files
// ---------------------------------------------------------------------------------------------

bool MainWindow::maybeSave()
{
    if (!session_.needsSave()) {
        return true;
    }
    const auto answer = QMessageBox::question(this, "OusiaSheets",
        QString("是否存储对“%1”所做的更改？").arg(QString::fromStdString(session_.displayTitle())),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (answer == QMessageBox::Save) {
        return saveDocument();
    }
    return answer == QMessageBox::Discard;
}

void MainWindow::newDocument()
{
    if (!maybeSave()) {
        return;
    }
    std::string error;
    if (!session_.newDocument(&error)) {
        showMessages(QString::fromStdString(error));
        return;
    }
    const auto& sheets = session_.model().sheets();
    canvas_->showSheet(sheets.empty() ? core::kInvalidId : sheets.front().id);
}

bool MainWindow::openFile(const std::string& path)
{
    if (!maybeSave()) {
        return false;
    }
    std::string error;
    if (!session_.open(path, &error)) {
        showMessages(QString("无法打开“%1”：%2").arg(QString::fromStdString(path), QString::fromStdString(error)));
        return false;
    }
    const core::EntityId active = session_.model().settings().activeSheetId;
    const auto& sheets = session_.model().sheets();
    canvas_->showSheet(session_.model().sheetById(active) != nullptr ? active : (sheets.empty() ? core::kInvalidId : sheets.front().id));
    return true;
}

bool MainWindow::saveDocument()
{
    if (!session_.hasFile()) {
        return saveDocumentAs();
    }
    std::string error;
    if (!session_.save(&error)) {
        showMessages("存储失败：" + QString::fromStdString(error));
        return false;
    }
    return true;
}

bool MainWindow::saveDocumentAs()
{
    const QString suggested = QString::fromStdString(session_.displayTitle()) + ".ousia";
    QString path = QFileDialog::getSaveFileName(this, "存储文稿", startDirectory(session_) + "/" + suggested,
        "OusiaSheets 文稿 (*.ousia)");
    if (path.isEmpty()) {
        return false;
    }
    if (!path.endsWith(".ousia", Qt::CaseInsensitive)) {
        path += ".ousia";
    }
    std::string error;
    if (!session_.saveAs(path.toStdString(), &error)) {
        showMessages("存储失败：" + QString::fromStdString(error));
        return false;
    }
    return true;
}

bool MainWindow::saveToFile(const std::string& path, std::string* error)
{
    const bool saved = session_.saveAs(path, error);
    if (saved) {
        updateTitle();
    }
    return saved;
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (maybeSave()) {
        canvas_->finishEditing(false);
        session_.setActiveSheet(canvas_->currentSheet());
        event->accept();
    } else {
        event->ignore();
    }
}

// ---------------------------------------------------------------------------------------------
// tool pages
// ---------------------------------------------------------------------------------------------

void MainWindow::showScriptLibrary()
{
    showToolPage(0);
}

void MainWindow::showSqlWorkbench()
{
    showToolPage(1);
}

// A tool page takes the place of the canvas; asking for the page that is
// already shown brings the sheet back.
void MainWindow::showToolPage(int index)
{
    if (canvas_->currentTool() == index && lastSheet_ != core::kInvalidId) {
        canvas_->showSheet(lastSheet_);
    } else {
        canvas_->showTool(index);
    }
}

// ---------------------------------------------------------------------------------------------
// inserting
// ---------------------------------------------------------------------------------------------

core::Table* MainWindow::focusTable() const
{
    const SelectionState& selection = canvas_->selection();
    return selection.hasTableFocus() ? session_.model().tableById(selection.activeTable) : nullptr;
}

std::vector<core::CellKey> MainWindow::selectedKeys() const
{
    std::vector<core::CellKey> keys;
    const core::Table* table = focusTable();
    const SelectionState& selection = canvas_->selection();
    if (table == nullptr || !selection.cells.has_value()) {
        return keys;
    }
    for (int row = selection.cells->row1; row <= selection.cells->row2; ++row) {
        for (int col = selection.cells->col1; col <= selection.cells->col2; ++col) {
            keys.push_back(core::CellKey{table->id(), table->rowIdAt(row), table->colIdAt(col)});
        }
    }
    return keys;
}

void MainWindow::insertObject(std::unique_ptr<core::CanvasObject> object, const QString& failure)
{
    object->setSheetId(canvas_->currentSheet());
    auto command = std::make_unique<app::AddObjectCommand>(std::move(object));
    app::AddObjectCommand* added = command.get();
    // Only a kept command outlives execute(); its id is read then and only then.
    if (session_.execute(std::move(command))) {
        canvas_->focusObject(added->objectId());
    } else {
        showMessages(failure);
    }
}

void MainWindow::insertTable()
{
    const core::EntityId sheet = canvas_->currentSheet();
    if (sheet == core::kInvalidId) {
        showMessages("请先显示一个工作表");
        return;
    }
    core::DocumentModel& model = session_.model();
    const QPointF at = canvas_->freePosition(QSizeF(400, 170));
    insertObject(app::makeTable(model, sheet, model.uniqueObjectName(sheet, "表格"), at.x(), at.y(), 4, 3), "无法插入表格");
}

void MainWindow::insertChart()
{
    const core::EntityId sheet = canvas_->currentSheet();
    if (sheet == core::kInvalidId) {
        showMessages("请先显示一个工作表");
        return;
    }
    core::DocumentModel& model = session_.model();
    auto chart = std::make_unique<core::Chart>(model.allocId(), sheet, model.uniqueObjectName(sheet, "图表"));
    chart->title = "图表";
    const SelectionState& selection = canvas_->selection();
    if (selection.isCellSelection() && model.tableById(selection.activeTable) != nullptr) {
        // A chart made while cells are selected reads those cells.
        const core::Table& table = *model.tableById(selection.activeTable);
        core::ChartSource source;
        source.tableId = table.id();
        source.startRowId = table.rowIdAt(selection.cells->row1);
        source.startColId = table.colIdAt(selection.cells->col1);
        source.endRowId = table.rowIdAt(selection.cells->row2);
        source.endColId = table.colIdAt(selection.cells->col2);
        core::setChartSource(*chart, source);
        chart->title = table.name();
    }
    const QPointF at = canvas_->freePosition(QSizeF(440, 300));
    chart->setBounds(core::Rect{at.x(), at.y(), 440.0, 300.0});
    insertObject(std::move(chart), "无法插入图表");
}

void MainWindow::insertText()
{
    const core::EntityId sheet = canvas_->currentSheet();
    if (sheet == core::kInvalidId) {
        showMessages("请先显示一个工作表");
        return;
    }
    core::DocumentModel& model = session_.model();
    auto text = std::make_unique<core::TextBox>(model.allocId(), sheet, model.uniqueObjectName(sheet, "文本"));
    text->text = "文本";
    const QPointF at = canvas_->freePosition(QSizeF(260, 70));
    text->setBounds(core::Rect{at.x(), at.y(), 260.0, 70.0});
    insertObject(std::move(text), "无法插入文本框");
}

void MainWindow::insertShape(const QString& kind)
{
    const core::EntityId sheet = canvas_->currentSheet();
    if (sheet == core::kInvalidId) {
        showMessages("请先显示一个工作表");
        return;
    }
    core::DocumentModel& model = session_.model();
    auto shape = std::make_unique<core::Shape>(model.allocId(), sheet, model.uniqueObjectName(sheet, "形状"));
    shape->shapeKind = kind.toStdString();
    const QPointF at = canvas_->freePosition(QSizeF(220, 130));
    shape->setBounds(core::Rect{at.x(), at.y(), kind == "line" ? 220.0 : 220.0, kind == "line" ? 24.0 : 130.0});
    insertObject(std::move(shape), "无法插入形状");
}

void MainWindow::insertQueryTable()
{
    const core::EntityId sheet = canvas_->currentSheet();
    if (sheet == core::kInvalidId) {
        showMessages("请先显示一个工作表");
        return;
    }
    // The new table starts with a statement over the first table of the document.
    QString statement;
    for (const sql::TableInfo& info : session_.sql().tables()) {
        if (!info.isQueryTable) {
            statement = QString("SELECT *\nFROM \"%1\"\nLIMIT 100").arg(QString::fromStdString(info.qualifiedName));
            break;
        }
    }
    if (statement.isEmpty()) {
        showMessages("文稿中还没有可查询的表格");
        return;
    }
    core::DocumentModel& model = session_.model();
    auto query = std::make_unique<core::QueryTable>(model.allocId(), sheet, model.uniqueObjectName(sheet, "查询表"));
    query->sqlText = statement.toStdString();
    const QPointF at = canvas_->freePosition(QSizeF(440, 220));
    query->setBounds(core::Rect{at.x(), at.y(), 440.0, 220.0});
    insertObject(std::move(query), "无法插入查询表");
}

core::EntityId MainWindow::insertImageFile(const std::string& path, const QPointF& position, std::string* error)
{
    QFile file(QString::fromStdString(path));
    if (!file.open(QIODevice::ReadOnly)) {
        if (error != nullptr) {
            *error = "无法读取文件";
        }
        return core::kInvalidId;
    }
    const QByteArray bytes = file.readAll();
    QImageReader reader(QString::fromStdString(path));
    reader.setAutoTransform(true);
    const QSize size = reader.size();
    if (!size.isValid() || size.isEmpty()) {
        if (error != nullptr) {
            *error = "不是可识别的图片格式";
        }
        return core::kInvalidId;
    }
    const QByteArray format = reader.format().toLower();
    const std::string mimeType = "image/" + std::string(format == "jpg" ? "jpeg" : format.constData());
    const std::string sha = session_.storeMedia(mimeType, std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())),
        size.width(), size.height());
    if (sha.empty()) {
        if (error != nullptr) {
            *error = "无法把图片存入文稿";
        }
        return core::kInvalidId;
    }
    const core::EntityId sheet = canvas_->currentSheet();
    if (sheet == core::kInvalidId) {
        if (error != nullptr) {
            *error = "请先显示一个工作表";
        }
        return core::kInvalidId;
    }
    core::DocumentModel& model = session_.model();
    auto image = std::make_unique<core::Image>(model.allocId(), sheet, model.uniqueObjectName(sheet, "图片"));
    image->sha256 = sha;
    image->mimeType = mimeType;
    // Shown at its own size, but never larger than 480 x 360.
    const double scale = std::min({1.0, 480.0 / size.width(), 360.0 / size.height()});
    image->setBounds(core::Rect{position.x(), position.y(), size.width() * scale, size.height() * scale});
    auto command = std::make_unique<app::AddObjectCommand>(std::move(image));
    app::AddObjectCommand* added = command.get();
    if (!session_.execute(std::move(command))) {
        if (error != nullptr) {
            *error = "无法把图片放到画布上";
        }
        return core::kInvalidId;
    }
    canvas_->focusObject(added->objectId());
    return added->objectId();
}

// ---------------------------------------------------------------------------------------------
// rows, columns and styles of the selected cells
// ---------------------------------------------------------------------------------------------

void MainWindow::insertRows(bool above)
{
    const SelectionState selection = canvas_->selection();
    const core::Table* table = focusTable();
    if (table == nullptr || !selection.cells.has_value()) {
        return;
    }
    const int first = above ? selection.cells->row1 : selection.cells->row2 + 1;
    const int count = std::max(1, selection.cells->rowCount());
    if (session_.execute(std::make_unique<app::InsertRowsCommand>(table->id(), first, count))) {
        SelectionState next = selection;
        next.cells = CellRange{first, selection.cells->col1, first + count - 1, selection.cells->col2};
        next.anchorRow = first;
        next.anchorCol = selection.cells->col1;
        next.currentRow = first;
        next.currentCol = selection.cells->col1;
        canvas_->setSelection(next);
    }
}

void MainWindow::insertColumns(bool left)
{
    const SelectionState selection = canvas_->selection();
    const core::Table* table = focusTable();
    if (table == nullptr || !selection.cells.has_value()) {
        return;
    }
    const int first = left ? selection.cells->col1 : selection.cells->col2 + 1;
    const int count = std::max(1, selection.cells->colCount());
    if (session_.execute(std::make_unique<app::InsertColumnsCommand>(table->id(), first, count))) {
        SelectionState next = selection;
        next.cells = CellRange{selection.cells->row1, first, selection.cells->row2, first + count - 1};
        next.anchorRow = selection.cells->row1;
        next.anchorCol = first;
        next.currentRow = selection.cells->row1;
        next.currentCol = first;
        canvas_->setSelection(next);
    }
}

void MainWindow::deleteAxis(bool rows)
{
    const SelectionState selection = canvas_->selection();
    const core::Table* table = focusTable();
    if (table == nullptr || !selection.cells.has_value()) {
        return;
    }
    const int first = rows ? selection.cells->row1 : selection.cells->col1;
    const int count = rows ? selection.cells->rowCount() : selection.cells->colCount();
    std::unique_ptr<app::ICommand> command = rows
        ? std::unique_ptr<app::ICommand>(std::make_unique<app::RemoveRowsCommand>(table->id(), first, count))
        : std::unique_ptr<app::ICommand>(std::make_unique<app::RemoveColumnsCommand>(table->id(), first, count));
    const bool removed = session_.execute(std::move(command));
    if (removed) {
        // Stay where the rows or columns were, inside what is left.
        const core::Table* now = session_.model().tableById(table->id());
        const int row = std::min(first, now->rowCount() - 1);
        const int col = std::min(first, now->colCount() - 1);
        canvas_->focusCell(table->id(), rows ? row : selection.cells->row1, rows ? selection.cells->col1 : col);
    }
}

namespace {

// *over* on top of *base*: what the upper style does not set is inherited.
void overlayStyle(core::CellStyle& base, const core::CellStyle& over)
{
    if (!over.fontFamily.empty()) {
        base.fontFamily = over.fontFamily;
    }
    if (over.fontSize > 0.0) {
        base.fontSize = over.fontSize;
    }
    base.bold = base.bold || over.bold;
    base.italic = base.italic || over.italic;
    base.underline = base.underline || over.underline;
    base.strike = base.strike || over.strike;
    if (!over.textColor.empty()) {
        base.textColor = over.textColor;
    }
    if (!over.bgColor.empty()) {
        base.bgColor = over.bgColor;
    }
    if (over.hAlign != core::HAlign::Auto) {
        base.hAlign = over.hAlign;
    }
    base.wrapText = base.wrapText || over.wrapText;
    if (over.top.isVisible()) {
        base.top = over.top;
    }
    if (over.right.isVisible()) {
        base.right = over.right;
    }
    if (over.bottom.isVisible()) {
        base.bottom = over.bottom;
    }
    if (over.left.isVisible()) {
        base.left = over.left;
    }
}

} // namespace

core::CellStyle MainWindow::effectiveStyle(const core::Table& table, int row, int col) const
{
    const core::StylePool& styles = session_.model().styles();
    core::CellStyle style;
    if (col >= 0 && col < table.colCount()) {
        if (const core::CellStyle* column = styles.find(table.cols[static_cast<std::size_t>(col)].styleId)) {
            overlayStyle(style, *column);
        }
    }
    if (row >= 0 && row < table.rowCount()) {
        const core::Table::Row& record = table.rows[static_cast<std::size_t>(row)];
        if (const core::CellStyle* rowStyle = styles.find(record.styleId)) {
            overlayStyle(style, *rowStyle);
        }
        if (const auto found = record.cells.find(table.colIdAt(col)); found != record.cells.end()) {
            if (const core::CellStyle* own = styles.find(found->second.styleId)) {
                overlayStyle(style, *own);
            }
        }
    }
    return style;
}

void MainWindow::toggleStyle(void (*change)(core::CellStyle&))
{
    const SelectionState selection = canvas_->selection();
    const core::Table* table = focusTable();
    if (table == nullptr || !selection.cells.has_value()) {
        return;
    }
    // What the current cell has decides what the toggle means for the selection.
    core::CellStyle style = effectiveStyle(*table, selection.currentRow, selection.currentCol);
    change(style);
    applyStyleToSelection(style);
}

void MainWindow::applyStyleToSelection(const core::CellStyle& style)
{
    const std::vector<core::CellKey> keys = selectedKeys();
    if (keys.empty()) {
        return;
    }
    const std::int32_t styleId = session_.model().internStyle(style);
    session_.execute(std::make_unique<app::SetCellStylesCommand>(keys, styleId, -1));
}

// ---------------------------------------------------------------------------------------------
// clipboard
// ---------------------------------------------------------------------------------------------

void MainWindow::copySelection(bool cut)
{
    const SelectionState selection = canvas_->selection();
    if (selection.isCellSelection()) {
        const core::Grid* grid = session_.model().gridById(selection.activeTable);
        if (grid != nullptr && (!cut || !grid->isQueryTable())) {
            clipboard_->copyCells(selection.activeTable, *selection.cells, cut ? ClipboardService::Action::Cut : ClipboardService::Action::Copy);
        }
    } else if (!selection.objects.empty()) {
        clipboard_->copyObjects(selection.objects, cut ? ClipboardService::Action::Cut : ClipboardService::Action::Copy);
    }
}

void MainWindow::pasteClipboard()
{
    const SelectionState selection = canvas_->selection();
    if (selection.isCellSelection() || selection.hasTableFocus()) {
        clipboard_->pasteCells(selection.activeTable, selection.currentRow, selection.currentCol);
        return;
    }
    const core::EntityId sheet = canvas_->currentSheet();
    if (sheet != core::kInvalidId) {
        clipboard_->pasteObjects(sheet, 24.0, 24.0);
    }
}

// ---------------------------------------------------------------------------------------------
// export and import
// ---------------------------------------------------------------------------------------------

bool MainWindow::exportCsv(core::EntityId tableId, const std::string& path, std::string* error)
{
    if (tableId == core::kInvalidId) {
        tableId = canvas_->selection().hasTableFocus() ? canvas_->selection().activeTable : core::kInvalidId;
    }
    if (session_.model().gridById(tableId) == nullptr) {
        if (error != nullptr) {
            *error = "没有可导出的表格";
        }
        return false;
    }
    return files::gridToCsv(session_.model(), tableId, path, ',', false, error);
}

bool MainWindow::exportJson(core::EntityId tableId, const std::string& path, std::string* error)
{
    if (tableId == core::kInvalidId) {
        tableId = canvas_->selection().hasTableFocus() ? canvas_->selection().activeTable : core::kInvalidId;
    }
    const core::Grid* grid = session_.model().gridById(tableId);
    if (grid == nullptr) {
        if (error != nullptr) {
            *error = "没有可导出的表格";
        }
        return false;
    }
    const std::string text = io::exportJson(*grid, true, &session_.model().formats()) + "\n";
    QFile file(QString::fromStdString(path));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text) || file.write(text.data(), static_cast<qint64>(text.size())) < 0) {
        if (error != nullptr) {
            *error = "无法写入 " + path;
        }
        return false;
    }
    return true;
}

bool MainWindow::exportPdf(const std::string& path, std::string* error)
{
    return files::sheetToPdf(session_.model(), canvas_->currentSheet(), path, error);
}

bool MainWindow::exportPng(const std::string& path, std::string* error)
{
    return files::sheetToPng(session_.model(), canvas_->currentSheet(), path, 2.0, error);
}

bool MainWindow::exportSvg(const std::string& path, std::string* error)
{
    return files::sheetToSvg(session_.model(), canvas_->currentSheet(), path, error);
}

bool MainWindow::exportDocumentJson(const std::string& path, std::string* error)
{
    return files::documentToJson(session_.model(), path, error);
}

bool MainWindow::importFromFile(const std::string& path, std::string* error)
{
    if (canvas_->currentSheet() == core::kInvalidId) {
        if (error != nullptr) {
            *error = "请先显示一个工作表";
        }
        return false;
    }
    return files::importFile(session_, path, canvas_->currentSheet(), error);
}

void MainWindow::exportWithDialog(const std::function<bool(const std::string&, std::string*)>& writer, const QString& caption,
    const QString& filter, const QString& suffix)
{
    QString name = QString::fromStdString(session_.displayTitle());
    if (session_.hasFile()) {
        name = QFileInfo(name).completeBaseName();
    }
    QString path = QFileDialog::getSaveFileName(this, caption, startDirectory(session_) + "/" + name + suffix, filter);
    if (path.isEmpty()) {
        return;
    }
    if (!path.endsWith(suffix, Qt::CaseInsensitive)) {
        path += suffix;
    }
    std::string error;
    if (!writer(path.toStdString(), &error)) {
        showMessages("导出失败：" + QString::fromStdString(error));
        return;
    }
    showMessages("已导出到 " + path);
}

void MainWindow::exportTableWithDialog(bool csv)
{
    // The table that has the focus, or one the user picks.
    core::EntityId tableId = canvas_->selection().hasTableFocus() ? canvas_->selection().activeTable : core::kInvalidId;
    if (tableId == core::kInvalidId) {
        QStringList names;
        QList<core::EntityId> ids;
        if (const core::Sheet* sheet = session_.model().sheetById(canvas_->currentSheet())) {
            for (const auto& object : sheet->objects) {
                if (object->type() == core::ObjectType::Table || object->type() == core::ObjectType::QueryTable) {
                    names << QString("%1 (%2)").arg(QString::fromStdString(object->name()),
                        QString::fromUtf8(core::objectTypeName(object->type()) == "table" ? "表格" : "查询表"));
                    ids << object->id();
                }
            }
        }
        if (ids.isEmpty()) {
            showMessages("这个工作表上没有表格");
            return;
        }
        bool ok = false;
        const QString chosen = QInputDialog::getItem(this, "导出表格", "要导出的表格", names, 0, false, &ok);
        if (!ok) {
            return;
        }
        tableId = ids.value(names.indexOf(chosen), core::kInvalidId);
    }
    exportWithDialog([this, tableId, csv](const std::string& path, std::string* error) {
        return csv ? exportCsv(tableId, path, error) : exportJson(tableId, path, error);
    }, csv ? "导出表格为 CSV" : "导出表格为 JSON", csv ? "CSV 文件 (*.csv)" : "JSON 文件 (*.json)", csv ? ".csv" : ".json");
}

// ---------------------------------------------------------------------------------------------
// sheets
// ---------------------------------------------------------------------------------------------

void MainWindow::addSheet()
{
    auto command = std::make_unique<app::AddSheetCommand>();
    app::AddSheetCommand* added = command.get();
    if (session_.execute(std::move(command))) {
        canvas_->showSheet(added->sheetId());
    }
}

void MainWindow::renameSheet()
{
    const core::Sheet* sheet = session_.model().sheetById(canvas_->currentSheet());
    if (sheet == nullptr) {
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, "重新命名工作表", "工作表名称：", QLineEdit::Normal,
        QString::fromStdString(sheet->name), &ok);
    if (!ok) {
        return;
    }
    const std::string text = name.trimmed().toStdString();
    if (text.empty() || text == sheet->name) {
        return;
    }
    if (!session_.execute(std::make_unique<app::RenameSheetCommand>(sheet->id, text))) {
        showMessages("无法重新命名工作表：名称无效或已被另一个工作表使用");
    }
}

void MainWindow::duplicateSheet(core::EntityId sheetId)
{
    if (session_.model().sheetById(sheetId) == nullptr) {
        return;
    }
    canvas_->finishEditing(false);
    auto command = std::make_unique<app::DuplicateSheetCommand>(sheetId);
    app::DuplicateSheetCommand* duplicated = command.get();
    if (session_.execute(std::move(command))) {
        canvas_->showSheet(duplicated->copyId());
    }
}

void MainWindow::deleteSheet(core::EntityId sheetId)
{
    const core::Sheet* sheet = session_.model().sheetById(sheetId);
    if (sheet == nullptr) {
        return;
    }
    if (session_.model().sheets().size() <= 1) {
        showMessages("文稿至少需要保留一个工作表");
        return;
    }
    canvas_->finishEditing(false);
    if (QMessageBox::question(this, "删除工作表", QString("删除工作表“%1”及其上的所有对象？此操作可以撤销。")
            .arg(QString::fromStdString(sheet->name)))
        == QMessageBox::Yes) {
        session_.execute(std::make_unique<app::RemoveSheetCommand>(sheetId));
    }
}

void MainWindow::exportSheetCsv(core::EntityId sheetId)
{
    if (sheetId == core::kInvalidId) {
        sheetId = canvas_->currentSheet();
    }
    const core::Sheet* sheet = session_.model().sheetById(sheetId);
    if (sheet == nullptr) {
        return;
    }
    std::vector<std::pair<std::string, core::EntityId>> tables;
    for (const auto& object : sheet->objects) {
        if (object->type() == core::ObjectType::Table || object->type() == core::ObjectType::QueryTable) {
            tables.emplace_back(object->name(), object->id());
        }
    }
    if (tables.empty()) {
        showMessages("这个工作表上没有可导出的表格");
        return;
    }
    if (tables.size() == 1) {
        exportWithDialog([this, id = tables.front().second](const std::string& path, std::string* error) { return exportCsv(id, path, error); },
            "导出工作表为 CSV", "CSV 文件 (*.csv)", ".csv");
        return;
    }
    // Several tables: one file each, named after its table, in one folder.
    const QString folder = QFileDialog::getExistingDirectory(this, "每张表格保存为一个 CSV 文件", startDirectory(session_));
    if (folder.isEmpty()) {
        return;
    }
    int written = 0;
    std::string firstError;
    for (const auto& [name, id] : tables) {
        QString fileName = QString::fromStdString(name);
        for (QChar& c : fileName) {
            if (QString("/\\:*?\"<>|").contains(c)) {
                c = QLatin1Char('_');
            }
        }
        std::string error;
        if (exportCsv(id, QDir(folder).filePath(fileName + ".csv").toStdString(), &error)) {
            ++written;
        } else if (firstError.empty()) {
            firstError = error;
        }
    }
    showMessages(written == static_cast<int>(tables.size()) ? QString("已把 %1 张表格导出到 %2").arg(written).arg(folder)
                                                            : QString("导出了 %1 张表格，%2").arg(written).arg(QString::fromStdString(firstError)));
}

// ---------------------------------------------------------------------------------------------
// the menu of the selection
// ---------------------------------------------------------------------------------------------

void MainWindow::showCanvasContextMenu()
{
    const SelectionState& selection = canvas_->selection();
    const bool objects = !selection.isCellSelection() && !selection.objects.empty();
    if (!objects && !selection.isCellSelection()) {
        return; // nothing under the cursor and nothing selected
    }
    updateActions();
    // Shown without blocking: the window keeps serving the canvas while the
    // menu is up, and the menu goes with the window.
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const auto add = [this, menu](const char* name) {
        if (QAction* found = actions_.value(QLatin1String(name))) {
            menu->addAction(found);
        }
    };
    if (objects) {
        add("duplicateObjects");
        add("delete");
        menu->addSeparator();
        add("bringToFront");
        add("bringForward");
        add("sendBackward");
        add("sendToBack");
        menu->addSeparator();
        add("lockObjects");
        add("unlockObjects");
        // A table picked as a whole: what is done to its cells and bands.
        if (selection.objects.size() == 1 && session_.model().tableById(selection.objects.front()) != nullptr) {
            menu->addSeparator();
            add("insertRowsBelow");
            add("insertColsRight");
            add("toFooterRows");
        }
    } else {
        add("cut");
        add("copy");
        add("paste");
        menu->addSeparator();
        add("insertRowsAbove");
        add("insertRowsBelow");
        add("deleteRows");
        add("hideRows");
        add("showRows");
        menu->addSeparator();
        add("insertColsLeft");
        add("insertColsRight");
        add("deleteCols");
        add("hideCols");
        add("showCols");
        menu->addSeparator();
        add("sortAscending");
        add("sortDescending");
        menu->addSeparator();
        add("toHeaderRows");
        add("toFooterRows");
        add("toBodyRows");
        // The menu of a column strip offers the formula of the column (doc 01 section 4).
        if (selection.cells->colCount() == 1) {
            menu->addSeparator();
            add("editColumnFormula");
            add("clearColumnFormula");
        }
        menu->addSeparator();
        add("mergeCells");
        add("unmergeCells");
    }
    menu->popup(QCursor::pos());
}

// ---------------------------------------------------------------------------------------------
// column formulas
// ---------------------------------------------------------------------------------------------

void MainWindow::editSelectedColumnFormula()
{
    const SelectionState& selection = canvas_->selection();
    const core::Table* table = selection.hasTableFocus() ? session_.model().tableById(selection.activeTable) : nullptr;
    if (table == nullptr || !selection.isCellSelection() || selection.cells->colCount() != 1) {
        showMessages("请先选择一列，或把光标放在要编辑公式的列里");
        return;
    }
    const CellRange columns = selection.cells->normalized();
    // A whole column previews its first data row; a cell selection the row
    // of the current cell.
    const bool wholeColumn = columns.row1 == 0 && columns.row2 == table->rowCount() - 1;
    canvas_->finishEditing(false);
    canvas_->editColumnFormula(selection.activeTable, columns.col1, wholeColumn ? -1 : selection.currentRow);
}

void MainWindow::clearSelectedColumnFormula()
{
    const SelectionState& selection = canvas_->selection();
    const core::Table* table = selection.hasTableFocus() ? session_.model().tableById(selection.activeTable) : nullptr;
    if (table == nullptr || !selection.isCellSelection() || selection.cells->colCount() != 1) {
        showMessages("请先选择要清除公式的列");
        return;
    }
    canvas_->finishEditing(false);
    canvas_->clearColumnFormula(selection.activeTable, selection.cells->normalized().col1);
}

// ---------------------------------------------------------------------------------------------
// objects
// ---------------------------------------------------------------------------------------------

// What the object commands act on: the selected objects, or the table of the selected cells.
std::vector<core::EntityId> MainWindow::objectTargets() const
{
    const SelectionState& selection = canvas_->selection();
    std::vector<core::EntityId> ids = selection.objects;
    if (selection.isCellSelection() && std::find(ids.begin(), ids.end(), selection.activeTable) == ids.end()) {
        ids.push_back(selection.activeTable);
    }
    return ids;
}

void MainWindow::duplicateObjects()
{
    const std::vector<core::EntityId> ids = objectTargets();
    const core::EntityId sheetId = canvas_->currentSheet();
    core::DocumentModel& model = session_.model();
    if (ids.empty() || model.sheetById(sheetId) == nullptr) {
        return;
    }
    canvas_->finishEditing(true);
    // Copied together, so that the copy of a chart reads the copy of its table.
    auto group = std::make_unique<GroupCommand>("制作对象副本");
    app::CopyIds copies(model);
    for (const core::EntityId id : ids) {
        (void)copies.copyOf(id);
    }
    std::vector<core::EntityId> added;
    for (const core::EntityId id : ids) {
        const core::CanvasObject* object = model.objectById(id);
        if (object == nullptr) {
            continue;
        }
        app::ObjectCopy copy = app::copyObject(model, *object, sheetId, copies);
        const core::Rect bounds = copy.object->bounds();
        copy.object->setBounds(core::Rect{bounds.x + 20.0, bounds.y + 20.0, bounds.width, bounds.height});
        added.push_back(copy.object->id());
        group->add(std::make_unique<app::AddObjectCommand>(std::move(copy.object)));
    }
    if (session_.execute(std::move(group)) && !added.empty()) {
        SelectionState next;
        next.objects = added;
        canvas_->setSelection(next);
    }
}

void MainWindow::restackObjects(const QString& how)
{
    const std::vector<core::EntityId> ids = objectTargets();
    const core::EntityId sheetId = canvas_->currentSheet();
    const core::Sheet* sheet = session_.model().sheetById(sheetId);
    if (ids.empty() || sheet == nullptr) {
        return;
    }
    const auto chosen = [&ids](core::EntityId id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); };

    // The sheet bottom to top, as it is stacked now.
    std::vector<core::EntityId> order;
    std::vector<core::EntityId> selected;
    std::vector<core::EntityId> rest;
    for (const auto& object : sheet->objects) {
        order.push_back(object->id());
        (chosen(object->id()) ? selected : rest).push_back(object->id());
    }
    if (how == QLatin1String("bringToFront")) {
        order = rest;
        order.insert(order.end(), selected.begin(), selected.end());
    } else if (how == QLatin1String("sendToBack")) {
        order = selected;
        order.insert(order.end(), rest.begin(), rest.end());
    } else if (how == QLatin1String("bringForward")) {
        // Each chosen object steps over the next one up that was not chosen.
        for (std::size_t i = order.size() - 1; i > 0; --i) {
            if (chosen(order[i - 1]) && !chosen(order[i])) {
                std::swap(order[i - 1], order[i]);
            }
        }
    } else if (how == QLatin1String("sendBackward")) {
        for (std::size_t i = 1; i < order.size(); ++i) {
            if (chosen(order[i]) && !chosen(order[i - 1])) {
                std::swap(order[i - 1], order[i]);
            }
        }
    } else {
        return;
    }
    session_.execute(std::make_unique<app::SetObjectOrderCommand>(sheetId, order));
}

void MainWindow::setObjectsLocked(bool locked)
{
    const std::vector<core::EntityId> ids = objectTargets();
    if (!ids.empty()) {
        session_.execute(std::make_unique<app::SetObjectsLockedCommand>(ids, locked));
    }
}

// ---------------------------------------------------------------------------------------------
// rows and columns: hiding, bands, sorting
// ---------------------------------------------------------------------------------------------

std::vector<int> MainWindow::selectedPositions(bool rows) const
{
    const SelectionState& selection = canvas_->selection();
    std::vector<int> positions;
    if (!selection.cells.has_value()) {
        return positions;
    }
    const CellRange range = selection.cells->normalized();
    const int first = rows ? range.row1 : range.col1;
    const int last = rows ? range.row2 : range.col2;
    for (int position = first; position <= last; ++position) {
        positions.push_back(position);
    }
    return positions;
}

void MainWindow::setAxisHidden(bool rows)
{
    const core::Table* table = focusTable();
    const std::vector<int> positions = selectedPositions(rows);
    if (table == nullptr || positions.empty()) {
        return;
    }
    // Hide what is shown; show everything selected when it all is hidden.
    bool anyShown = false;
    for (const int position : positions) {
        anyShown = anyShown || (rows ? !table->isRowHidden(position) : !table->isColHidden(position));
    }
    std::unique_ptr<app::ICommand> command = rows
        ? std::unique_ptr<app::ICommand>(std::make_unique<app::SetRowsHiddenCommand>(table->id(), positions, anyShown))
        : std::unique_ptr<app::ICommand>(std::make_unique<app::SetColumnsHiddenCommand>(table->id(), positions, anyShown));
    session_.execute(std::move(command));
}

void MainWindow::showHiddenAxis(bool rows)
{
    const core::Table* table = focusTable();
    if (table == nullptr) {
        return;
    }
    std::vector<int> positions;
    for (int position = 0; position < (rows ? table->rowCount() : table->colCount()); ++position) {
        if (rows ? table->isRowHidden(position) : table->isColHidden(position)) {
            positions.push_back(position);
        }
    }
    std::unique_ptr<app::ICommand> command = rows
        ? std::unique_ptr<app::ICommand>(std::make_unique<app::SetRowsHiddenCommand>(table->id(), positions, false))
        : std::unique_ptr<app::ICommand>(std::make_unique<app::SetColumnsHiddenCommand>(table->id(), positions, false));
    session_.execute(std::move(command));
}

void MainWindow::convertRowsToBand(const QString& band)
{
    core::Table* table = focusTable();
    const std::vector<int> positions = selectedPositions(true);
    if (table == nullptr || positions.empty()) {
        return;
    }
    const int first = positions.front();
    const int last = positions.back();
    const int count = table->rowCount();
    core::Table::Options options = table->options;
    if (band == QLatin1String("header")) {
        // Header rows are the top rows of the table: the rows above the
        // selection become header rows with it.
        if (last + 1 > core::Table::kMaxHeaderRows) {
            showMessages("表格最多可以有 5 个标题行");
            return;
        }
        options.headerRows = last + 1;
        options.footerRows = std::min(options.footerRows, std::max(0, count - options.headerRows - 1));
    } else if (band == QLatin1String("footer")) {
        // Footer rows are the bottom rows of the table.
        if (count - first > core::Table::kMaxFooterRows) {
            showMessages("表尾行必须是表格最下面的行，最多 5 行");
            return;
        }
        options.footerRows = count - first;
        options.headerRows = std::min(options.headerRows, std::max(0, count - options.footerRows - 1));
    } else {
        options.headerRows = std::min(options.headerRows, first);
        options.footerRows = std::min(options.footerRows, std::max(0, count - last - 1));
    }
    session_.execute(std::make_unique<app::SetTableOptionsCommand>(table->id(), options));
}

void MainWindow::sortByColumn(bool descending)
{
    const SelectionState& selection = canvas_->selection();
    const core::Table* table = focusTable();
    if (table == nullptr || !selection.cells.has_value()) {
        return;
    }
    // A column picked by its header, or the column of the current cell.
    const CellRange range = selection.cells->normalized();
    const int col = range.col1 == range.col2 ? range.col1 : selection.currentCol;
    if (col < 0 || col >= table->colCount()) {
        return;
    }
    // The rule first and the new row order last: one undo takes both back.
    const std::vector<app::SortLevel> levels{{table->colIdAt(col), !descending}};
    auto group = std::make_unique<GroupCommand>(descending ? "按列降序排列" : "按列升序排列");
    group->add(std::make_unique<app::SetTableRulesCommand>(table->id(), app::SetTableRulesCommand::Rules::Sort,
        app::sortRulesJson(levels)));
    group->add(std::make_unique<app::ReorderRowsCommand>(table->id(), app::sortedRowOrder(session_.model(), *table, levels)));
    session_.execute(std::move(group));
}

// ---------------------------------------------------------------------------------------------
// find, about
// ---------------------------------------------------------------------------------------------

void MainWindow::openFindDialog()
{
    canvas_->finishEditing(false);
    auto* dialog = new FindDialog(session_, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::finished, this, [this, dialog](int) {
        const auto target = dialog->takePendingTarget();
        if (!target.has_value()) {
            return;
        }
        const core::Sheet* sheet = session_.model().sheetOfObject(target->tableId);
        if (sheet != nullptr) {
            canvas_->showSheet(sheet->id);
            canvas_->focusCell(target->tableId, target->row, target->col);
        }
    });
    dialog->show();
}

void MainWindow::showAbout() const
{
    QMessageBox::about(const_cast<MainWindow*>(this), "关于 OusiaSheets",
        "<h3>OusiaSheets 0.1.0</h3>"
        "<p>Apple Numbers 风格的自由画布电子表格。</p>"
        "<p>文稿是一个 SQLite 单文件（<code>.ousia</code>）；列公式是 JavaScript 混合公式，"
        "属于整列、对该列的数据行逐行计算，由 QuickJS-ng 沙箱求值；文档内的表格可以用只读 SQL 查询。</p>"
        "<p>C++20 · Qt 6 · SQLite · QuickJS-ng</p>");
}

void MainWindow::showShortcuts() const
{
    QMessageBox::information(const_cast<MainWindow*>(this), "键盘快捷键",
        "<table cellspacing='4'>"
        "<tr><td>新建 / 打开 / 存储</td><td>Ctrl+N / Ctrl+O / Ctrl+S</td></tr>"
        "<tr><td>撤销 / 重做</td><td>Ctrl+Z / Ctrl+Y（或 Ctrl+Shift+Z）</td></tr>"
        "<tr><td>编辑当前列的公式（公式属于整列）</td><td>=（或点击列头的 fx 徽标）</td></tr>"
        "<tr><td>上一行 / 下一行的同一列</td><td>列名$1 / 列名$-1（如 余额$1）</td></tr>"
        "<tr><td>加粗 / 斜体 / 下划线</td><td>Ctrl+B / Ctrl+I / Ctrl+U</td></tr>"
        "<tr><td>插入上方 / 下方行</td><td>Alt+↑ / Alt+↓</td></tr>"
        "<tr><td>插入左侧 / 右侧列</td><td>Alt+← / Alt+→</td></tr>"
        "<tr><td>缩放画布</td><td>Ctrl++ / Ctrl+- / Ctrl+0</td></tr>"
        "<tr><td>切换右侧检查器</td><td>Ctrl+Alt+I</td></tr>"
        "<tr><td>JS 函数库 / SQL 查询工作台</td><td>Ctrl+Shift+J / Ctrl+Shift+Q</td></tr>"
        "<tr><td>查找与替换</td><td>Ctrl+F</td></tr>"
        "<tr><td>删除所选内容</td><td>Delete</td></tr>"
        "<tr><td>移动对象</td><td>方向键（Shift+方向键 10 像素）</td></tr>"
        "</table>");
}

} // namespace ousia::ui
