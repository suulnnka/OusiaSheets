#include "ui/panels/SqlWorkbenchView.h"

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "core/util/Clock.h"
#include "core/util/ColumnLabel.h"
#include "core/value/ValueFormatter.h"
#include "sql/SqlQueryEngine.h"
#include "ui/Theme.h"
#include "ui/inspector/InspectorWidgets.h"
#include "ui/panels/CodeHighlighters.h"

#include <QCompleter>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ousia::ui {

namespace {

// The widgets of one workbench instance. The frozen header declares no
// members, so the state lives here, keyed by the view.
struct SqlWorkbenchState {
    app::DocumentSession* session = nullptr;
    bool loading = false;
    // The result of the last successful run, for 复制为静态表格.
    core::QueryResult lastResult;

    QTreeWidget* schemaTree = nullptr;
    QListWidget* savedQueries = nullptr;
    QLineEdit* queryName = nullptr;
    CompletableTextEdit* sqlEditor = nullptr;
    QPushButton* runButton = nullptr;
    QPushButton* createQueryTableButton = nullptr;
    QPushButton* copyAsTableButton = nullptr;
    QPushButton* querySaveButton = nullptr;
    QPushButton* queryDeleteButton = nullptr;
    QTableWidget* resultView = nullptr;
    QLabel* statusLabel = nullptr;
    QLabel* resultSummary = nullptr;
};

std::unordered_map<const SqlWorkbenchView*, SqlWorkbenchState*>& sqlWorkbenchStates()
{
    static std::unordered_map<const SqlWorkbenchView*, SqlWorkbenchState*> map;
    return map;
}

SqlWorkbenchState& wb(const SqlWorkbenchView* view)
{
    return *sqlWorkbenchStates().at(view);
}

app::DocumentSession& ses(const SqlWorkbenchView* view)
{
    return *wb(view).session;
}

// Text of a cell value for the result table and for the copied static table.
QString valueText(const core::CellValue& value)
{
    if (value.isEmpty()) {
        return QString();
    }
    return QString::fromStdString(value.toPlainString());
}

} // namespace

// The private helpers of the frozen-header class: free functions over its state.
static void deleteQuery(SqlWorkbenchView* view);
static void saveQuery(SqlWorkbenchView* view);
static void copyResultAsTable(SqlWorkbenchView* view);
static void createQueryTable(SqlWorkbenchView* view);
static void runStatement(SqlWorkbenchView* view);

SqlWorkbenchView::SqlWorkbenchView(app::DocumentSession& session, QWidget* parent)
    : QWidget(parent)
{
    SqlWorkbenchView* view = this;
    sqlWorkbenchStates().emplace(this, new SqlWorkbenchState());
    SqlWorkbenchState& s = wb(view);
    s.session = &session;

    QPalette pagePalette = palette();
    pagePalette.setColor(QPalette::Window, QColor("#F6F7F9"));
    setPalette(pagePalette);
    setAutoFillBackground(true);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* splitter = new QSplitter(this);
    splitter->setChildrenCollapsible(false);
    layout->addWidget(splitter);

    // ---- left column: schema and saved queries ------------------------------
    auto* left = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(14, 14, 10, 14);
    leftLayout->setSpacing(8);
    leftLayout->addWidget(sectionHeading("数据结构", left));
    s.schemaTree = new QTreeWidget(left);
    s.schemaTree->setObjectName("schemaTree");
    s.schemaTree->setFont(theme().sans(theme().chromeFontSize + 0.5));
    s.schemaTree->setHeaderLabel("工作表 / 表格 / 列");
    s.schemaTree->setColumnCount(1);
    leftLayout->addWidget(s.schemaTree, 1);

    leftLayout->addSpacing(4);
    leftLayout->addWidget(sectionHeading("已保存的查询", left));
    s.savedQueries = new QListWidget(left);
    s.savedQueries->setObjectName("savedQueries");
    s.savedQueries->setFont(theme().sans(theme().chromeFontSize + 0.5));
    leftLayout->addWidget(s.savedQueries, 1);

    auto* queryNameRow = new QHBoxLayout;
    s.queryName = new QLineEdit(left);
    s.queryName->setObjectName("queryName");
    s.queryName->setPlaceholderText("查询名称");
    queryNameRow->addWidget(s.queryName, 1);
    leftLayout->addLayout(queryNameRow);

    auto* queryButtons = new QHBoxLayout;
    queryButtons->setSpacing(6);
    s.querySaveButton = new QPushButton("保存", left);
    s.querySaveButton->setObjectName("querySaveButton");
    s.queryDeleteButton = new QPushButton("删除", left);
    s.queryDeleteButton->setObjectName("queryDeleteButton");
    queryButtons->addWidget(s.querySaveButton, 1);
    queryButtons->addWidget(s.queryDeleteButton);
    leftLayout->addLayout(queryButtons);

    // ---- centre column: editor and result ------------------------------------
    auto* centre = new QWidget(splitter);
    auto* centreLayout = new QVBoxLayout(centre);
    centreLayout->setContentsMargins(10, 14, 14, 14);
    centreLayout->setSpacing(10);

    auto* toolRow = new QHBoxLayout;
    toolRow->setSpacing(8);
    s.runButton = new QPushButton("▶ 运行", centre);
    s.runButton->setObjectName("runButton");
    s.runButton->setToolTip("运行只读 SQL 查询 (Ctrl+Enter)");
    s.createQueryTableButton = new QPushButton("在画布上创建查询表", centre);
    s.createQueryTableButton->setObjectName("createQueryTableButton");
    s.copyAsTableButton = new QPushButton("复制为静态表格", centre);
    s.copyAsTableButton->setObjectName("copyAsTableButton");
    toolRow->addWidget(s.runButton);
    toolRow->addWidget(s.createQueryTableButton);
    toolRow->addWidget(s.copyAsTableButton);
    toolRow->addStretch(1);
    auto* roBadge = new QLabel("只读 SQLite 沙箱", centre);
    roBadge->setFont(theme().sans(theme().chromeFontSize - 0.5));
    roBadge->setStyleSheet("color: #6D5CE7; background: #EFEBFD; border-radius: 9px; padding: 2px 9px;");
    toolRow->addWidget(roBadge);
    centreLayout->addLayout(toolRow);

    auto* editorSplitter = new QSplitter(Qt::Vertical, centre);
    editorSplitter->setChildrenCollapsible(false);

    s.sqlEditor = new CompletableTextEdit(editorSplitter);
    s.sqlEditor->setObjectName("sqlEditor");
    s.sqlEditor->setFont(theme().monospace(theme().baseFontSize));
    s.sqlEditor->setPlaceholderText("SELECT …\nFROM \"工作表::表格\"");
    new SqlHighlighter(s.sqlEditor->document());
    editorSplitter->addWidget(s.sqlEditor);

    auto* resultPane = new QWidget(editorSplitter);
    auto* resultLayout = new QVBoxLayout(resultPane);
    resultLayout->setContentsMargins(0, 8, 0, 0);
    resultLayout->setSpacing(6);

    auto* resultHeader = new QHBoxLayout;
    resultHeader->addWidget(sectionHeading("查询结果", resultPane));
    s.resultSummary = new QLabel(resultPane);
    s.resultSummary->setFont(theme().sans(theme().chromeFontSize));
    s.resultSummary->setStyleSheet("color: #6B7280;");
    resultHeader->addWidget(s.resultSummary, 1);
    resultLayout->addLayout(resultHeader);

    s.resultView = new QTableWidget(resultPane);
    s.resultView->setObjectName("resultView");
    s.resultView->setFont(theme().sans(theme().chromeFontSize + 0.5));
    s.resultView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    s.resultView->setSelectionMode(QAbstractItemView::NoSelection);
    s.resultView->setAlternatingRowColors(true);
    s.resultView->setShowGrid(false);
    s.resultView->verticalHeader()->setVisible(false);
    s.resultView->horizontalHeader()->setStretchLastSection(true);
    resultLayout->addWidget(s.resultView, 1);
    editorSplitter->addWidget(resultPane);
    editorSplitter->setSizes({340, 260});
    centreLayout->addWidget(editorSplitter, 1);

    s.statusLabel = new QLabel("输入 SELECT 语句后按 Ctrl+Enter 运行", centre);
    s.statusLabel->setObjectName("statusLabel");
    s.statusLabel->setFont(theme().sans(theme().chromeFontSize));
    s.statusLabel->setStyleSheet("color: #6B7280;");
    s.statusLabel->setWordWrap(true);
    centreLayout->addWidget(s.statusLabel);

    splitter->addWidget(left);
    splitter->addWidget(centre);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    left->setMinimumWidth(230);
    left->setMaximumWidth(320);

    // ---- behaviour ----------------------------------------------------------
    // Running refreshes the schema first: the workbench always sees the
    // document as it is right now.
    connect(s.runButton, &QPushButton::clicked, this, [view] { runStatement(view); });
    connect(s.sqlEditor, &CompletableTextEdit::executeRequested, this, [view] { runStatement(view); });
    connect(s.sqlEditor, &CompletableTextEdit::textChanged, this, [view] {
        SqlWorkbenchState& state = wb(view);
        if (state.loading) {
            return;
        }
        state.statusLabel->clear();
    });
    connect(s.createQueryTableButton, &QPushButton::clicked, this, [view] { createQueryTable(view); });
    connect(s.copyAsTableButton, &QPushButton::clicked, this, [view] { copyResultAsTable(view); });
    connect(s.querySaveButton, &QPushButton::clicked, this, [view] { saveQuery(view); });
    connect(s.queryDeleteButton, &QPushButton::clicked, this, [view] { deleteQuery(view); });
    connect(s.savedQueries, &QListWidget::itemDoubleClicked, this, [view](QListWidgetItem* item) {
        const int index = item->data(Qt::UserRole).toInt();
        const std::vector<core::SavedSqlQuery>& queries = ses(view).model().sqlQueries();
        if (index >= 0 && index < static_cast<int>(queries.size())) {
            wb(view).sqlEditor->setPlainText(QString::fromStdString(queries[static_cast<std::size_t>(index)].sqlText));
        }
    });
    // A double click inserts a table or column name at the caret.
    connect(s.schemaTree, &QTreeWidget::itemDoubleClicked, this, [view](QTreeWidgetItem* item, int) {
        const QString name = item->data(0, Qt::UserRole).toString();
        if (!name.isEmpty()) {
            wb(view).sqlEditor->insertSqlName(name);
        }
    });

    connect(&ses(view), &app::DocumentSession::schemaChanged, this, &SqlWorkbenchView::schemaChanged);
    connect(&ses(view), &app::DocumentSession::documentChanged, this, &SqlWorkbenchView::documentChanged);
    connect(&ses(view), &app::DocumentSession::documentReplaced, this, [view] {
        wb(view).lastResult.clear();
        view->schemaChanged();
        view->documentChanged({});
    });

    // The tree the view opens with.
    static_cast<void>(ses(view).refreshSqlSchema(true));
    schemaChanged();
    documentChanged({});
}

SqlWorkbenchView::~SqlWorkbenchView()
{
    delete sqlWorkbenchStates().extract(this).mapped();
}

// ---------------------------------------------------------------------------------------------
// the schema tree and the saved queries
// ---------------------------------------------------------------------------------------------

void SqlWorkbenchView::schemaChanged()
{
    SqlWorkbenchView* view = this;
    SqlWorkbenchState& s = wb(view);
    s.loading = true;
    s.schemaTree->clear();
    QStringList words;
    const std::vector<sql::TableInfo>& tables = ses(view).sql().tables();
    // Sheet → table → columns; query tables are marked.
    std::unordered_map<std::string, QTreeWidgetItem*> sheetItems;
    for (const sql::TableInfo& table : tables) {
        const QString sheetName = QString::fromStdString(table.sheetName);
        QTreeWidgetItem* sheetItem = nullptr;
        const auto existing = sheetItems.find(table.sheetName);
        if (existing != sheetItems.end()) {
            sheetItem = existing->second;
        } else {
            sheetItem = new QTreeWidgetItem(s.schemaTree, QStringList{sheetName.isEmpty() ? "表格" : sheetName});
            sheetItems.emplace(table.sheetName, sheetItem);
        }
        const QString qualified = QString::fromStdString(table.qualifiedName);
        const QString label = table.isQueryTable ? QString("%1 （SQL 查询表）").arg(QString::fromStdString(table.name))
                                                 : QString::fromStdString(table.name);
        auto* tableItem = new QTreeWidgetItem(sheetItem, QStringList{label});
        tableItem->setToolTip(0, qualified);
        tableItem->setData(0, Qt::UserRole, qualified);
        for (std::size_t c = 0; c < table.columns.size(); ++c) {
            QString columnLabel2 = QString::fromStdString(table.columns[c]);
            if (c < table.columnTypes.size() && !table.columnTypes[c].empty() && table.columnTypes[c] != "BLANK") {
                columnLabel2 += QString(" · %1").arg(QString::fromStdString(table.columnTypes[c]));
            }
            auto* columnItem = new QTreeWidgetItem(tableItem, QStringList{columnLabel2});
            if (!table.columns[c].empty()) {
                const QString columnName = QString::fromStdString(table.columns[c]);
                columnItem->setData(0, Qt::UserRole, columnName);
                words << columnName;
            }
        }
        words << qualified;
    }
    s.schemaTree->expandAll();
    s.sqlEditor->setWords(words);
    s.loading = false;
}

void SqlWorkbenchView::documentChanged(const std::vector<core::DocumentChangeEvent>& events)
{
    SqlWorkbenchView* view = this;
    SqlWorkbenchState& s = wb(view);
    if (s.loading) {
        return;
    }
    // Only the saved queries are this page's business; the schema rebuilds
    // through schemaChanged() when the session says so.
    bool queriesChanged = events.empty();
    for (const core::DocumentChangeEvent& event : events) {
        if (event.kind == core::DocumentChangeEvent::Kind::SqlQueriesChanged) {
            queriesChanged = true;
            break;
        }
    }
    if (!queriesChanged) {
        return;
    }
    s.loading = true;
    s.savedQueries->clear();
    const std::vector<core::SavedSqlQuery>& queries = ses(view).model().sqlQueries();
    for (std::size_t i = 0; i < queries.size(); ++i) {
        auto* item = new QListWidgetItem(QString::fromStdString(queries[i].name), s.savedQueries);
        item->setToolTip(QString::fromStdString(queries[i].sqlText));
        item->setData(Qt::UserRole, static_cast<int>(i));
    }
    s.loading = false;
}

// ---------------------------------------------------------------------------------------------
// running statements
// ---------------------------------------------------------------------------------------------

static void runStatement(SqlWorkbenchView* view)
{
    SqlWorkbenchState& s = wb(view);
    const std::string text = s.sqlEditor->toPlainText().trimmed().toStdString();
    if (text.empty()) {
        s.statusLabel->setText("输入一条 SQL 语句");
        return;
    }
    static_cast<void>(ses(view).refreshSqlSchema());
    const sql::SqlRun run = ses(view).sql().run(text);
    if (!run.ok()) {
        s.lastResult.clear();
        s.resultView->setRowCount(0);
        s.resultView->setColumnCount(0);
        s.resultSummary->clear();
        const QString label = QString::fromUtf8(sql::sqlErrorLabel(run.error.kind));
        s.statusLabel->setStyleSheet("color: #C62828;");
        s.statusLabel->setText(QString("%1：%2").arg(label, QString::fromStdString(run.error.message)));
        return;
    }

    s.lastResult = run.output.toQueryResult();
    s.loading = true;
    s.resultView->clear();
    s.resultView->setColumnCount(static_cast<int>(run.output.columns.size()));
    QStringList headers;
    for (const std::string& column : run.output.columns) {
        headers << QString::fromStdString(column);
    }
    s.resultView->setHorizontalHeaderLabels(headers);
    s.resultView->setRowCount(static_cast<int>(run.output.rows.size()));
    for (int row = 0; row < static_cast<int>(run.output.rows.size()); ++row) {
        const std::vector<core::CellValue>& values = run.output.rows[static_cast<std::size_t>(row)];
        for (int col = 0; col < static_cast<int>(values.size()); ++col) {
            s.resultView->setItem(row, col, new QTableWidgetItem(valueText(values[static_cast<std::size_t>(col)])));
        }
    }
    s.loading = false;

    s.resultSummary->setText(QString("· %1 行 × %2 列").arg(run.output.rows.size()).arg(run.output.columns.size()));
    QString status = QString("%1 行 · 耗时 %2 ms").arg(run.output.rows.size()).arg(run.output.elapsedMs, 0, 'f', 1);
    if (run.output.truncated) {
        status += " · 结果已截断";
    }
    if (!run.output.warnings.empty()) {
        status += QString(" · %1").arg(QString::fromStdString(run.output.warnings.front()));
    }
    s.statusLabel->setStyleSheet("color: #15803D;");
    s.statusLabel->setText(status);
}

// ---------------------------------------------------------------------------------------------
// canvas objects from statements
// ---------------------------------------------------------------------------------------------

static void createQueryTable(SqlWorkbenchView* view)
{
    SqlWorkbenchState& s = wb(view);
    const std::string text = s.sqlEditor->toPlainText().trimmed().toStdString();
    if (text.empty()) {
        const QString message = "请输入一条 SQL 语句，再创建查询表";
        s.statusLabel->setText(message);
        emit view->messageRaised(message);
        return;
    }
    if (ses(view).model().sheets().empty()) {
        const QString message = "文稿还没有工作表";
        s.statusLabel->setText(message);
        emit view->messageRaised(message);
        return;
    }
    const core::EntityId sheetId = ses(view).activeSheet() != core::kInvalidId && ses(view).model().sheetById(ses(view).activeSheet()) != nullptr
        ? ses(view).activeSheet()
        : ses(view).model().sheets().front().id;
    core::DocumentModel& model = ses(view).model();
    auto query = std::make_unique<core::QueryTable>(model.allocId(), sheetId, model.uniqueObjectName(sheetId, "查询表"));
    query->sqlText = text;
    query->setBounds(core::Rect{60.0, 60.0, 440.0, 220.0});
    auto command = std::make_unique<app::AddObjectCommand>(std::move(query));
    app::AddObjectCommand* added = command.get();
    if (!ses(view).execute(std::move(command))) {
        return;
    }
    ses(view).refreshQueryTable(added->objectId());
    emit view->objectRequested(added->objectId());
    s.statusLabel->setText(QString("已在画布上创建查询表“%1”")
        .arg(QString::fromStdString(model.queryTableById(added->objectId()) != nullptr
                ? model.queryTableById(added->objectId())->name()
                : std::string("查询表"))));
}

static void copyResultAsTable(SqlWorkbenchView* view)
{
    SqlWorkbenchState& s = wb(view);
    if (s.lastResult.empty()) {
        const QString message = "请先运行一条查询，再复制结果";
        s.statusLabel->setText(message);
        emit view->messageRaised(message);
        return;
    }
    if (ses(view).model().sheets().empty()) {
        return;
    }
    const core::EntityId sheetId = ses(view).activeSheet() != core::kInvalidId && ses(view).model().sheetById(ses(view).activeSheet()) != nullptr
        ? ses(view).activeSheet()
        : ses(view).model().sheets().front().id;
    core::DocumentModel& model = ses(view).model();
    // One header row plus the body rows.
    const int rowCount = static_cast<int>(s.lastResult.rows.size()) + 1;
    const int colCount = static_cast<int>(s.lastResult.columns.size());
    auto table = app::makeTable(model, sheetId, model.uniqueObjectName(sheetId, "表格"), 60.0, 300.0, rowCount, colCount);

    // The header titles.
    for (int col = 0; col < colCount; ++col) {
        table->cellOrCreate(table->rowIdAt(0), table->colIdAt(col))
            .value = core::CellValue::text(s.lastResult.columns[static_cast<std::size_t>(col)]);
    }
    // The values.
    for (int row = 0; row < static_cast<int>(s.lastResult.rows.size()); ++row) {
        const std::vector<core::CellValue>& values = s.lastResult.rows[static_cast<std::size_t>(row)];
        for (int col = 0; col < static_cast<int>(values.size()); ++col) {
            table->cellOrCreate(table->rowIdAt(row + 1), table->colIdAt(col)).value = values[static_cast<std::size_t>(col)];
        }
    }
    auto command = std::make_unique<app::AddObjectCommand>(std::move(table));
    app::AddObjectCommand* added = command.get();
    if (!ses(view).execute(std::move(command))) {
        return;
    }
    emit view->objectRequested(added->objectId());
    s.statusLabel->setText("已把查询结果复制为静态表格");
}

// ---------------------------------------------------------------------------------------------
// saved queries
// ---------------------------------------------------------------------------------------------

static void saveQuery(SqlWorkbenchView* view)
{
    SqlWorkbenchState& s = wb(view);
    const std::string sqlText = s.sqlEditor->toPlainText().toStdString();
    if (sqlText.empty()) {
        s.statusLabel->setText("请先输入要保存的语句");
        return;
    }
    std::vector<core::SavedSqlQuery> updated = ses(view).model().sqlQueries();
    core::SavedSqlQuery query;
    query.id = 0;
    // A saved query needs a name; the field, or "查询 N" made unique.
    QString name = s.queryName->text().trimmed();
    if (name.isEmpty()) {
        int n = 1;
        const auto taken = [&updated](const QString& candidate) {
            return std::any_of(updated.begin(), updated.end(), [&candidate](const core::SavedSqlQuery& entry) {
                return QString::fromStdString(entry.name) == candidate;
            });
        };
        do {
            name = QString("查询 %1").arg(n++);
        } while (taken(name));
    }
    query.name = name.toStdString();
    query.sqlText = sqlText;
    query.description = s.queryName->text().trimmed().isEmpty() ? "从工作台保存" : std::string();
    query.autoRefresh = true;
    query.updatedAt = core::nowUnixMs();
    updated.push_back(std::move(query));
    if (ses(view).execute(std::make_unique<app::SetSqlQueriesCommand>(std::move(updated)))) {
        s.statusLabel->setText(QString("已保存查询“%1”").arg(name));
        s.queryName->clear();
    }
}

static void deleteQuery(SqlWorkbenchView* view)
{
    SqlWorkbenchState& s = wb(view);
    const int index = s.savedQueries->currentRow();
    const std::vector<core::SavedSqlQuery>& queries = ses(view).model().sqlQueries();
    if (index < 0 || index >= static_cast<int>(queries.size())) {
        s.statusLabel->setText("请选择要删除的查询");
        return;
    }
    std::vector<core::SavedSqlQuery> updated = queries;
    updated.erase(updated.begin() + index);
    if (ses(view).execute(std::make_unique<app::SetSqlQueriesCommand>(std::move(updated)))) {
        s.statusLabel->setText(QString("已删除查询“%1”").arg(QString::fromStdString(queries[static_cast<std::size_t>(index)].name)));
    }
}

} // namespace ousia::ui
