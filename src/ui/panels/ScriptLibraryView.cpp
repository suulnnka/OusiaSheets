#include "ui/panels/ScriptLibraryView.h"

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "core/util/ColumnLabel.h"
#include "core/util/Clock.h"
#include "core/value/ValueFormatter.h"
#include "ui/Theme.h"
#include "ui/panels/CodeHighlighters.h"
#include "ui/inspector/InspectorWidgets.h"

#include <QCheckBox>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <regex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ousia::ui {

namespace {

// The modules of one view: editors, the pending new module and the status
// line. The frozen header declares no members, so the state lives here, one
// entry per view instance.
struct ScriptLibraryState {
    app::DocumentSession* session = nullptr;
    bool loading = false;
    // The module the editors belong to; -1 is the pending new module.
    int editingIndex = -1;
    // The export function names of the module in the editor, for the dependents list.
    QStringList editedNames;

    QListWidget* moduleList = nullptr;
    QLineEdit* moduleName = nullptr;
    QLineEdit* moduleDescription = nullptr;
    QCheckBox* moduleEnabled = nullptr;
    QPlainTextEdit* moduleCode = nullptr;
    QLineEdit* testExpression = nullptr;
    QPushButton* testButton = nullptr;
    QLabel* testResult = nullptr;
    QPushButton* saveButton = nullptr;
    QListWidget* dependentsList = nullptr;
    QLabel* statusLabel = nullptr;
    QLabel* moduleSummary = nullptr;
    JsHighlighter* highlighter = nullptr;
};

std::unordered_map<const ScriptLibraryView*, ScriptLibraryState*>& scriptLibraryStates()
{
    static std::unordered_map<const ScriptLibraryView*, ScriptLibraryState*> map;
    return map;
}

ScriptLibraryState& sl(const ScriptLibraryView* view)
{
    return *scriptLibraryStates().at(view);
}

app::DocumentSession& ses(const ScriptLibraryView* view)
{
    return *sl(view).session;
}

// Function names the module's source exports: `export function NAME` and
// `export const NAME` (one level of the module surface).
QStringList exportedFunctionNames(const QString& source)
{
    QStringList names;
    static const QRegularExpression functionPattern(
        R"(export\s+(?:async\s+)?function\s+([A-Za-z_$][\w$]*))");
    static const QRegularExpression constPattern(R"(export\s+const\s+([A-Za-z_$][\w$]*))");
    auto it = functionPattern.globalMatch(source);
    while (it.hasNext()) {
        names << it.next().captured(1);
    }
    it = constPattern.globalMatch(source);
    while (it.hasNext()) {
        names << it.next().captured(1);
    }
    names.removeDuplicates();
    return names;
}

// "表名 列 B（标题）" of a formula column, or "" when the table is gone.
QString describeColumn(app::DocumentSession& session, const core::ColumnKey& key)
{
    const core::Table* table = session.model().tableById(key.tableId);
    if (table == nullptr) {
        return QString();
    }
    const int col = table->colPos(key.colId);
    if (col < 0) {
        return QString::fromStdString(table->name());
    }
    QString text = QString("%1 列 %2").arg(QString::fromStdString(table->name()),
        QString::fromStdString(core::columnLabel(col)));
    const std::string title = table->columnTitle(col);
    if (!title.empty()) {
        text += QString::fromUtf8("（") + QString::fromStdString(title) + QString::fromUtf8("）");
    }
    return text;
}

// Cell position of a dependents entry: the caller turns it into a selection.
struct DependentTarget {
    core::EntityId tableId = core::kInvalidId;
    int row = 0;
    int col = 0;
};

} // namespace

// The private helpers of the frozen-header class: free functions over its state.
static void refreshDependents(ScriptLibraryView* view);
static void runTestExpression(ScriptLibraryView* view);
static void saveModules(ScriptLibraryView* view);
static void deleteModule(ScriptLibraryView* view);
static void startNewModule(ScriptLibraryView* view);
static void loadModule(ScriptLibraryView* view, int index);

ScriptLibraryView::ScriptLibraryView(app::DocumentSession& session, QWidget* parent)
    : QWidget(parent)
{
    ScriptLibraryView* view = this;
    scriptLibraryStates().emplace(this, new ScriptLibraryState());
    ScriptLibraryState& s = sl(view);
    s.session = &session;

    // The look of a tool page, matching the light workspace chrome.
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

    // ---- left column: the module list ---------------------------------------
    auto* left = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(14, 14, 10, 14);
    leftLayout->setSpacing(8);

    auto* listHeading = new QHBoxLayout;
    listHeading->addWidget(sectionHeading("模块", left), 1);
    s.moduleSummary = new QLabel(left);
    s.moduleSummary->setFont(theme().sans(theme().chromeFontSize));
    s.moduleSummary->setStyleSheet("color: #6B7280; background: #EAECEF; border-radius: 8px; padding: 1px 7px;");
    listHeading->addWidget(s.moduleSummary);
    leftLayout->addLayout(listHeading);

    s.moduleList = new QListWidget(left);
    s.moduleList->setObjectName("moduleList");
    s.moduleList->setFont(theme().sans(theme().chromeFontSize + 1.0));
    leftLayout->addWidget(s.moduleList, 1);

    auto* moduleButtons = new QHBoxLayout;
    moduleButtons->setSpacing(6);
    auto* newButton = new QPushButton("+ 新建模块", left);
    newButton->setObjectName("newModuleButton");
    auto* deleteButton = new QPushButton("删除", left);
    deleteButton->setObjectName("deleteModuleButton");
    moduleButtons->addWidget(newButton, 1);
    moduleButtons->addWidget(deleteButton);
    leftLayout->addLayout(moduleButtons);

    leftLayout->addSpacing(4);
    leftLayout->addWidget(fieldLabel("名称", left));
    s.moduleName = new QLineEdit(left);
    s.moduleName->setObjectName("moduleName");
    s.moduleName->setPlaceholderText("例如：finance_utils");
    leftLayout->addWidget(s.moduleName);
    leftLayout->addWidget(fieldLabel("说明", left));
    s.moduleDescription = new QLineEdit(left);
    s.moduleDescription->setObjectName("moduleDescription");
    s.moduleDescription->setPlaceholderText("模块用途说明（可选）");
    leftLayout->addWidget(s.moduleDescription);
    s.moduleEnabled = new QCheckBox("启用", left);
    s.moduleEnabled->setObjectName("moduleEnabledBox");
    s.moduleEnabled->setChecked(true);
    leftLayout->addWidget(s.moduleEnabled);

    // ---- centre column: the code editor and the test pad ---------------------
    auto* centre = new QWidget(splitter);
    auto* centreLayout = new QVBoxLayout(centre);
    centreLayout->setContentsMargins(10, 14, 10, 14);
    centreLayout->setSpacing(10);

    auto* codeHeading = new QHBoxLayout;
    codeHeading->addWidget(sectionHeading("模块代码", centre), 1);
    auto* runtimeBadge = new QLabel("QuickJS-ng 沙箱", centre);
    runtimeBadge->setFont(theme().sans(theme().chromeFontSize - 0.5));
    runtimeBadge->setStyleSheet("color: #1D5BD6; background: #E8F1FE; border-radius: 9px; padding: 2px 9px;");
    codeHeading->addWidget(runtimeBadge);
    centreLayout->addLayout(codeHeading);

    s.moduleCode = new QPlainTextEdit(centre);
    s.moduleCode->setObjectName("moduleCode");
    s.moduleCode->setFont(theme().monospace(theme().baseFontSize));
    s.moduleCode->setPlaceholderText("export function twice(x) {\n  return x * 2;\n}");
    centreLayout->addWidget(s.moduleCode, 1);

    auto* testPad = new QFrame(centre);
    testPad->setObjectName("testPad");
    testPad->setStyleSheet(
        QString("#testPad { background: %1; border: 1px solid %2; border-radius: 10px; }")
            .arg(theme().cardFill.name(), theme().cardBorder.name()));
    auto* testLayout = new QVBoxLayout(testPad);
    testLayout->setContentsMargins(14, 12, 14, 12);
    testLayout->setSpacing(8);
    testLayout->addWidget(sectionHeading("快速测试", testPad));
    auto* expressionRow = new QHBoxLayout;
    expressionRow->setSpacing(8);
    s.testExpression = new QLineEdit(testPad);
    s.testExpression->setObjectName("testExpression");
    s.testExpression->setFont(theme().monospace(theme().baseFontSize - 0.5));
    s.testExpression->setPlaceholderText("twice(21)");
    s.testButton = new QPushButton("运行", testPad);
    s.testButton->setObjectName("testButton");
    expressionRow->addWidget(s.testExpression, 1);
    expressionRow->addWidget(s.testButton);
    testLayout->addLayout(expressionRow);
    s.testResult = new QLabel("输入表达式后点击“运行”验证结果", testPad);
    s.testResult->setObjectName("testResult");
    s.testResult->setFont(theme().monospace(theme().baseFontSize - 0.5));
    s.testResult->setStyleSheet(
        "background: #F7F8FA; color: #6B7280; border: 1px solid #EAEDF2; border-radius: 6px; padding: 6px 10px;");
    s.testResult->setWordWrap(true);
    testLayout->addWidget(s.testResult);

    auto* saveRow = new QHBoxLayout;
    saveRow->setSpacing(8);
    s.statusLabel = new QLabel(testPad);
    s.statusLabel->setObjectName("statusLabel");
    s.statusLabel->setFont(theme().sans(theme().chromeFontSize));
    s.statusLabel->setStyleSheet("color: #6B7280;");
    saveRow->addWidget(s.statusLabel, 1);
    s.saveButton = new QPushButton("保存模块", testPad);
    s.saveButton->setObjectName("saveButton");
    saveRow->addWidget(s.saveButton);
    testLayout->addLayout(saveRow);
    centreLayout->addWidget(testPad);

    // ---- right column: the formulas that call the module ----------------------
    auto* right = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(10, 14, 14, 14);
    rightLayout->setSpacing(8);
    rightLayout->addWidget(sectionHeading("依赖", right));
    auto* hint = new QLabel("调用所选模块导出函数的公式列（双击跳转）：", right);
    hint->setFont(theme().sans(theme().chromeFontSize));
    hint->setStyleSheet("color: #6B7280;");
    hint->setWordWrap(true);
    rightLayout->addWidget(hint);
    s.dependentsList = new QListWidget(right);
    s.dependentsList->setObjectName("dependentsList");
    s.dependentsList->setFont(theme().sans(theme().chromeFontSize + 0.5));
    rightLayout->addWidget(s.dependentsList, 1);

    splitter->addWidget(left);
    splitter->addWidget(centre);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setStretchFactor(2, 0);
    left->setMinimumWidth(200);
    left->setMaximumWidth(280);
    right->setMinimumWidth(220);
    right->setMaximumWidth(340);
    resize(900, 700);

    s.highlighter = new JsHighlighter(s.moduleCode->document());

    // ---- behaviour ----------------------------------------------------------
    const auto loadEditedIntoEditors = [view](int index) { loadModule(view, index); };
    connect(s.moduleList, &QListWidget::currentRowChanged, this, loadEditedIntoEditors);

    connect(newButton, &QPushButton::clicked, this, [view] { startNewModule(view); });
    connect(deleteButton, &QPushButton::clicked, this, [view] { deleteModule(view); });
    connect(s.saveButton, &QPushButton::clicked, this, [view] { saveModules(view); });
    connect(s.testButton, &QPushButton::clicked, this, [view] { runTestExpression(view); });
    connect(s.testExpression, &QLineEdit::returnPressed, this, [view] { runTestExpression(view); });
    // An edited module is a pending change of its list entry; keep the name
    // and description in step so the list shows what will be saved.
    connect(s.moduleName, &QLineEdit::textEdited, this, [view](const QString& text) {
        ScriptLibraryState& state = sl(view);
        if (state.editingIndex >= 0 && !state.loading) {
            if (QListWidgetItem* item = state.moduleList->item(state.editingIndex)) {
                item->setText(text.isEmpty() ? "未命名模块" : text);
            }
        }
    });
    connect(s.dependentsList, &QListWidget::itemDoubleClicked, this, [view](QListWidgetItem* item) {
        const qint64 tableId = item->data(Qt::UserRole).toLongLong();
        if (tableId > 0) {
            emit view->cellRequested(static_cast<core::EntityId>(tableId), item->data(Qt::UserRole + 1).toInt(),
                item->data(Qt::UserRole + 2).toInt());
        }
    });

    connect(&ses(view), &app::DocumentSession::documentChanged, this, &ScriptLibraryView::documentChanged);
    connect(&ses(view), &app::DocumentSession::documentReplaced, this, [view] { view->documentChanged({}); });
    // Modules that fail to load are reported here as well.
    connect(&ses(view), &app::DocumentSession::messageRaised, this, [view](const QString& text) {
        ScriptLibraryState& state = sl(view);
        state.statusLabel->setText(text);
    });

    documentChanged({});
}

ScriptLibraryView::~ScriptLibraryView()
{
    delete scriptLibraryStates().extract(this).mapped();
}

// ---------------------------------------------------------------------------------------------
// the module list and the editors
// ---------------------------------------------------------------------------------------------

static void loadModule(ScriptLibraryView* view, int index)
{
    ScriptLibraryState& s = sl(view);
    if (s.loading) {
        return;
    }
    s.loading = true;
    s.editingIndex = index;
    const std::vector<core::CustomFunction>& functions = ses(view).model().customFunctions();
    if (index >= 0 && index < static_cast<int>(functions.size())) {
        const core::CustomFunction& module = functions[static_cast<std::size_t>(index)];
        s.moduleName->setText(QString::fromStdString(module.name));
        s.moduleDescription->setText(QString::fromStdString(module.description));
        s.moduleEnabled->setChecked(module.enabled);
        s.moduleCode->setPlainText(QString::fromStdString(module.code));
    } else {
        s.moduleName->clear();
        s.moduleDescription->clear();
        s.moduleEnabled->setChecked(true);
        s.moduleCode->clear();
    }
    s.loading = false;
    s.editedNames = exportedFunctionNames(s.moduleCode->toPlainText());
    refreshDependents(view);
}

static void startNewModule(ScriptLibraryView* view)
{
    ScriptLibraryState& s = sl(view);
    // A name that is not taken yet: 模块 1, 模块 2, ...
    int n = 1;
    const auto taken = [view](const QString& candidate) {
        for (const core::CustomFunction& module : ses(view).model().customFunctions()) {
            if (QString::fromStdString(module.name) == candidate) {
                return true;
            }
        }
        return false;
    };
    QString name;
    do {
        name = QString("模块 %1").arg(n++);
    } while (taken(name));

    s.loading = true;
    s.editingIndex = -1;
    s.moduleName->setText(name);
    s.moduleDescription->clear();
    s.moduleEnabled->setChecked(true);
    s.moduleCode->clear();
    s.loading = false;

    s.moduleList->clearSelection();
    s.moduleList->setCurrentRow(-1);
    s.statusLabel->setText(QString("新模块“%1”，写好后点“保存”。").arg(name));
    s.editedNames.clear();
    refreshDependents(view);
}

static void deleteModule(ScriptLibraryView* view)
{
    ScriptLibraryState& s = sl(view);
    const std::vector<core::CustomFunction>& functions = ses(view).model().customFunctions();
    int index = s.editingIndex;
    if (index < 0 || index >= static_cast<int>(functions.size())) {
        index = s.moduleList->currentRow();
    }
    if (index < 0 || index >= static_cast<int>(functions.size())) {
        return;
    }
    std::vector<core::CustomFunction> updated = functions;
    const QString name = QString::fromStdString(updated[static_cast<std::size_t>(index)].name);
    updated.erase(updated.begin() + index);
    if (ses(view).execute(std::make_unique<app::SetCustomFunctionsCommand>(std::move(updated)))) {
        s.statusLabel->setText(QString("已删除模块“%1”").arg(name));
    }
}

// Assembles the whole library from the edited state and runs one command.
static void saveModules(ScriptLibraryView* view)
{
    ScriptLibraryState& s = sl(view);
    std::vector<core::CustomFunction> updated = ses(view).model().customFunctions();
    const QString name = s.moduleName->text().trimmed();
    const QString code = s.moduleCode->toPlainText();
    if (name.isEmpty()) {
        s.statusLabel->setText("请给模块起一个名称");
        emit view->messageRaised("请给模块起一个名称");
        return;
    }
    if (code.trimmed().isEmpty()) {
        s.statusLabel->setText("模块代码为空");
        emit view->messageRaised("模块代码为空");
        return;
    }

    // Another module already owns the name: refuse, the engine would clash.
    for (std::size_t i = 0; i < updated.size(); ++i) {
        const bool isEditedModule = s.editingIndex >= 0 && static_cast<int>(i) == s.editingIndex;
        if (!isEditedModule && QString::fromStdString(updated[i].name) == name) {
            s.statusLabel->setText(QString("名称“%1”已被其他模块使用").arg(name));
            emit view->messageRaised(QString("名称“%1”已被其他模块使用").arg(name));
            return;
        }
    }

    if (s.editingIndex >= 0 && s.editingIndex < static_cast<int>(updated.size())) {
        core::CustomFunction& module = updated[static_cast<std::size_t>(s.editingIndex)];
        module.name = name.toStdString();
        module.code = code.toStdString();
        module.description = s.moduleDescription->text().toStdString();
        module.enabled = s.moduleEnabled->isChecked();
        module.updatedAt = core::nowUnixMs();
    } else {
        core::CustomFunction module;
        module.id = 0;
        module.name = name.toStdString();
        module.code = code.toStdString();
        module.description = s.moduleDescription->text().toStdString();
        module.enabled = s.moduleEnabled->isChecked();
        module.updatedAt = core::nowUnixMs();
        updated.push_back(std::move(module));
    }

    // After the save the editors keep showing the module they belong to.
    const bool enabled = s.moduleEnabled->isChecked();
    const QStringList exports = exportedFunctionNames(code);
    const int savedIndex = s.editingIndex >= 0 ? s.editingIndex : static_cast<int>(updated.size()) - 1;
    QString loadError;
    const QMetaObject::Connection watcher = QObject::connect(
        &ses(view), &app::DocumentSession::messageRaised, view, [&loadError](const QString& text) {
            if (text.contains("脚本模块加载失败")) {
                loadError = text;
            }
        });
    const bool executed = ses(view).execute(std::make_unique<app::SetCustomFunctionsCommand>(std::move(updated)));
    QObject::disconnect(watcher);
    if (!executed) {
        return; // the refusal is on the status line through messageRaised
    }
    s.editingIndex = savedIndex;
    view->documentChanged({});
    if (!enabled) {
        s.statusLabel->setStyleSheet("color: #6B7280;");
        s.statusLabel->setText(QString("已保存模块“%1”（已停用）").arg(name));
        return;
    }
    const auto& loadedFunctions = ses(view).formulas().customFunctionNames();
    const bool allExportedLoaded = std::all_of(exports.begin(), exports.end(), [&](const QString& fn) {
        return std::find(loadedFunctions.begin(), loadedFunctions.end(), fn.toStdString()) != loadedFunctions.end();
    });
    if (!loadError.isEmpty() || !allExportedLoaded) {
        const QString message = QString("模块“%1”没有加载成功：请检查语法").arg(name);
        s.statusLabel->setStyleSheet("color: #C62828;");
        s.statusLabel->setText(message);
        emit view->messageRaised(message);
    } else {
        s.statusLabel->setStyleSheet("color: #15803D;");
        s.statusLabel->setText(QString("已保存模块“%1”").arg(name));
    }
}

// The quick test: one expression through the sandboxed engine.
static void runTestExpression(ScriptLibraryView* view)
{
    ScriptLibraryState& s = sl(view);
    const std::string expression = s.testExpression->text().toStdString();
    if (expression.empty()) {
        s.testResult->setStyleSheet(
            "background: #F7F8FA; color: #6B7280; border: 1px solid #EAEDF2; border-radius: 6px; padding: 6px 10px;");
        s.testResult->setText("输入一个表达式，例如 twice(21)");
        return;
    }
    std::string error;
    const std::optional<core::CellValue> value = ses(view).formulas().evaluateExpression(expression, &error);
    const core::FormatContext context{0, ses(view).model().settings().defaultCurrency};
    if (value.has_value()) {
        s.testResult->setStyleSheet(
            "background: #F0FDF4; color: #15803D; border: 1px solid #BBF7D0; border-radius: 6px; padding: 6px 10px;");
        s.testResult->setText(QString("= %1").arg(
            QString::fromStdString(core::ValueFormatter::text(*value, core::CellFormat{}, context))));
    } else {
        s.testResult->setStyleSheet(
            "background: #FEF2F2; color: #C62828; border: 1px solid #FECACA; border-radius: 6px; padding: 6px 10px;");
        s.testResult->setText(QString("错误：%1").arg(QString::fromStdString(error)));
    }
}

// ---------------------------------------------------------------------------------------------
// dependents and status
// ---------------------------------------------------------------------------------------------

static void refreshDependents(ScriptLibraryView* view)
{
    ScriptLibraryState& s = sl(view);
    s.loading = true;
    s.dependentsList->clear();
    for (const QString& name : s.editedNames) {
        const std::string functionName = name.toStdString();
        for (const core::ColumnKey& key : ses(view).formulas().dependentsOfCustomFunction(functionName)) {
            const QString text = describeColumn(ses(view), key);
            if (text.isEmpty()) {
                continue;
            }
            auto* item = new QListWidgetItem(QString("%1 调用 %2").arg(text, name), s.dependentsList);
            // Where the column lives: the canvas selects its first data row
            // on a double click.
            if (const core::Table* table = ses(view).model().tableById(key.tableId)) {
                const int col = table->colPos(key.colId);
                if (col >= 0) {
                    item->setData(Qt::UserRole, static_cast<qint64>(key.tableId));
                    item->setData(Qt::UserRole + 1, table->firstBodyRow());
                    item->setData(Qt::UserRole + 2, col);
                }
            }
        }
    }
    if (s.dependentsList->count() == 0) {
        s.dependentsList->addItem("还没有公式调用它");
    }
    s.loading = false;
}

void ScriptLibraryView::documentChanged(const std::vector<core::DocumentChangeEvent>& /*events*/)
{
    ScriptLibraryView* view = this;
    ScriptLibraryState& s = sl(view);
    if (s.loading) {
        return;
    }
    s.loading = true;
    const std::vector<core::CustomFunction>& functions = ses(view).model().customFunctions();

    // The module the editors show stays selected while it still exists; the
    // edited text of a pending new module survives unchanged.
    const int wanted = s.editingIndex;
    s.moduleList->clear();
    for (const core::CustomFunction& module : functions) {
        QString label = QString::fromStdString(module.name);
        if (!module.enabled) {
            label += " · 停用";
        }
        s.moduleList->addItem(label);
    }
    s.editingIndex = wanted >= 0 && wanted < static_cast<int>(functions.size()) ? wanted : -1;
    if (s.editingIndex >= 0) {
        s.moduleList->setCurrentRow(s.editingIndex);
    }
    s.moduleSummary->setText(QString("%1 个模块").arg(functions.size()));

    if (s.editingIndex >= 0) {
        // Reload the editors from the model (the change may have come from undo).
        const core::CustomFunction& module = functions[static_cast<std::size_t>(s.editingIndex)];
        if (s.moduleCode->toPlainText().toStdString() != module.code) {
            s.moduleCode->setPlainText(QString::fromStdString(module.code));
        }
        if (s.moduleName->text().toStdString() != module.name) {
            s.moduleName->setText(QString::fromStdString(module.name));
        }
        if (s.moduleDescription->text().toStdString() != module.description) {
            s.moduleDescription->setText(QString::fromStdString(module.description));
        }
        s.moduleEnabled->setChecked(module.enabled);
        s.editedNames = exportedFunctionNames(s.moduleCode->toPlainText());
    }
    s.loading = false;
    refreshDependents(view);
}

} // namespace ousia::ui
