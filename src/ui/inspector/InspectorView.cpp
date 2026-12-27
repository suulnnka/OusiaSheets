#include "ui/inspector/InspectorView.h"

#include "app/DocumentSession.h"
#include "app/RowSort.h"
#include "app/commands/Commands.h"
#include "core/util/ColumnLabel.h"
#include "core/value/ValueFormatter.h"
#include "ui/Theme.h"
#include "ui/inspector/ConditionalRulesEditor.h"
#include "ui/inspector/InspectorWidgets.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ousia::ui {

namespace {

constexpr int kColumnCount = 3; // thumbnails per row in the style gallery

// *over* on top of *base*: what the upper style sets wins, the rest inherits
// (column style, then row style, then the cell's own style).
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
    if (over.vAlign != core::VAlign::Middle) {
        base.vAlign = over.vAlign;
    }
    base.wrapText = base.wrapText || over.wrapText;
}

// The effective style of one cell: column style, then row style, then the
// cell's own style.
core::CellStyle composeStyle(const core::DocumentModel& model, const core::Table& table, int row, int col)
{
    const core::StylePool& styles = model.styles();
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
        // The cell's own style, the header cell of the column included.
        if (const core::Cell* cell = table.cell(record.id, table.colIdAt(col)); cell != nullptr) {
            if (const core::CellStyle* own = styles.find(cell->styleId)) {
                overlayStyle(style, *own);
            }
        }
    }
    return style;
}

// Cell keys of a range, in row-major order.
std::vector<core::CellKey> selectionKeys(const core::Table& table, const CellRange& range)
{
    std::vector<core::CellKey> keys;
    for (int row = range.row1; row <= range.row2; ++row) {
        for (int col = range.col1; col <= range.col2; ++col) {
            keys.push_back(core::CellKey{table.id(), table.rowIdAt(row), table.colIdAt(col)});
        }
    }
    return keys;
}

// Display text of a value for sorting and filtering.
std::string displayText(const core::DocumentModel& model, const core::CellValue& value)
{
    const core::FormatContext context{0, model.settings().defaultCurrency};
    return core::ValueFormatter::text(value, core::CellFormat{}, context);
}

// "1" and "1.5" parse, "abc" does not: numbers then compare numerically.
bool parseNumber(const std::string& text, double& out)
{
    try {
        std::size_t consumed = 0;
        const double value = std::stod(text, &consumed);
        while (consumed < text.size() && std::isspace(static_cast<unsigned char>(text[consumed]))) {
            ++consumed;
        }
        if (consumed != text.size() || !std::isfinite(value)) {
            return false;
        }
        out = value;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

QStringList rowsOfLines(const QPlainTextEdit& edit)
{
    QStringList lines = edit.toPlainText().split('\n', Qt::SkipEmptyParts);
    std::transform(lines.begin(), lines.end(), lines.begin(), [](const QString& line) { return line.trimmed(); });
    lines.removeAll(QString());
    return lines;
}

QScrollArea* makeScroller(QWidget* content)
{
    auto* scroll = new QScrollArea();
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(content);
    return scroll;
}

const core::Table* selectedTable(const core::DocumentModel& model, const SelectionState& selection)
{
    return selection.hasTableFocus() ? model.tableById(selection.activeTable) : nullptr;
}

// The first selected object of type *T*, or nullptr.
template <class T>
const T* selectedObjectOfType(const core::DocumentModel& model, const SelectionState& selection)
{
    for (const core::EntityId id : selection.objects) {
        if (const T* object = model.objectById<T>(id)) {
            return object;
        }
    }
    return nullptr;
}

// A text box's fields as a cell style, so the text toggles can work on both
// selections with one code path (the fields the box does not have stay out).
core::CellStyle styleOfTextBox(const core::TextBox& box)
{
    core::CellStyle style;
    style.fontFamily = box.fontFamily;
    style.fontSize = box.fontSize;
    style.bold = box.bold;
    style.italic = box.italic;
    style.textColor = box.color;
    style.hAlign = box.alignment == "center" ? core::HAlign::Center : (box.alignment == "right" ? core::HAlign::Right : core::HAlign::Left);
    style.wrapText = box.wrap;
    return style;
}

void writeStyleIntoTextBox(const core::CellStyle& style, core::TextBox& box)
{
    box.fontFamily = style.fontFamily;
    box.fontSize = style.fontSize;
    box.bold = style.bold;
    box.italic = style.italic;
    box.color = style.textColor;
    box.alignment = style.hAlign == core::HAlign::Center ? "center" : (style.hAlign == core::HAlign::Right ? "right" : "left");
    box.wrap = style.wrapText;
}

// Everything the three tabs show. The frozen header declares no members, so
// the widgets live here, one state per view instance.
struct InspectorState {
    app::DocumentSession* session = nullptr;
    SelectionState selection;
    bool loading = false;
    bool executing = false;

    QTabWidget* mainTabs = nullptr;
    QWidget* formatTab = nullptr;
    QWidget* subTabBar = nullptr;
    QHBoxLayout* subTabLayout = nullptr;
    QStackedWidget* formatStack = nullptr;
    QWidget* organizeTab = nullptr;
    QWidget* docTab = nullptr;
    QVBoxLayout* docTabLayout = nullptr;
    // What the format tab shows while nothing is selected.
    QWidget* emptyPage = nullptr;

    QWidget* tablePage = nullptr;
    QWidget* columnPage = nullptr;
    QWidget* cellPage = nullptr;
    QWidget* textPage = nullptr;
    QWidget* arrangePage = nullptr;
    QWidget* chartPage = nullptr;
    QWidget* seriesPage = nullptr;
    QWidget* shapePage = nullptr;
    QWidget* imagePage = nullptr;
    QWidget* querySqlPage = nullptr;
    QWidget* queryCellPage = nullptr;
    QWidget* documentPage = nullptr;

    // 表格
    QLineEdit* tableNameEdit = nullptr;
    QSpinBox* footerRowsSpin = nullptr;
    SwitchButton* showTitleSwitch = nullptr;
    SwitchButton* alternatingSwitch = nullptr;
    SwitchButton* freezeRowsSwitch = nullptr;
    SwitchButton* gridHSwitch = nullptr;
    SwitchButton* gridVSwitch = nullptr;
    std::vector<StyleThumbButton*> styleThumbs;

    // 列: the formula of the selected column
    QLabel* columnFormulaLabel = nullptr;
    QPlainTextEdit* columnFormulaText = nullptr;
    QPushButton* columnFormulaEditButton = nullptr;
    QPushButton* columnFormulaClearButton = nullptr;

    // 单元格
    QComboBox* formatKindCombo = nullptr;
    QSpinBox* decimalsSpin = nullptr;
    SwitchButton* thousandsSwitch = nullptr;
    SwitchButton* scientificSwitch = nullptr;
    SwitchButton* negRedSwitch = nullptr;
    SwitchButton* negParensSwitch = nullptr;
    QComboBox* currencyCombo = nullptr;
    QLineEdit* datePatternEdit = nullptr;
    QLineEdit* timePatternEdit = nullptr;
    QDoubleSpinBox* minSpin = nullptr;
    QDoubleSpinBox* maxSpin = nullptr;
    QDoubleSpinBox* stepSpin = nullptr;
    QPlainTextEdit* popupOptionsEdit = nullptr;
    QHBoxLayout* decimalsRow = nullptr;
    QHBoxLayout* thousandsRow = nullptr;
    QHBoxLayout* scientificRow = nullptr;
    QHBoxLayout* negativesRow = nullptr;
    QHBoxLayout* currencyRow = nullptr;
    QHBoxLayout* patternsRow = nullptr;
    QHBoxLayout* boundsRow = nullptr;
    QHBoxLayout* popupRow = nullptr;
    ConditionalRulesEditor* conditionalEditor = nullptr;

    // 文本
    QPlainTextEdit* textBoxContent = nullptr;
    QComboBox* fontFamilyCombo = nullptr;
    QDoubleSpinBox* fontSizeSpin = nullptr;
    QToolButton* boldToggle = nullptr;
    QToolButton* italicToggle = nullptr;
    QToolButton* underlineToggle = nullptr;
    QToolButton* strikeToggle = nullptr;
    ColorPickButton* textColorButton = nullptr;
    QComboBox* hAlignCombo = nullptr;
    QComboBox* vAlignCombo = nullptr;
    SwitchButton* wrapSwitch = nullptr;

    // 排列
    QWidget* cellGroup = nullptr;
    QWidget* objectGroup = nullptr;
    QDoubleSpinBox* rowHeightSpin = nullptr;
    QDoubleSpinBox* colWidthSpin = nullptr;
    QPushButton* mergeButton = nullptr;
    QPushButton* unmergeButton = nullptr;
    QDoubleSpinBox* xSpin = nullptr;
    QDoubleSpinBox* ySpin = nullptr;
    QDoubleSpinBox* widthSpin = nullptr;
    QDoubleSpinBox* heightSpin = nullptr;
    QDoubleSpinBox* rotationSpin = nullptr;
    SwitchButton* lockSwitch = nullptr;
    SwitchButton* visibleSwitch = nullptr;

    // 图表 / 系列数据
    QComboBox* chartTypeCombo = nullptr;
    QLineEdit* chartTitleEdit = nullptr;
    SwitchButton* chartLegendSwitch = nullptr;
    SwitchButton* chartDataLabelSwitch = nullptr;
    SwitchButton* chartGridSwitch = nullptr;
    QLabel* seriesSourceLabel = nullptr;
    SwitchButton* seriesNamesSwitch = nullptr;
    SwitchButton* seriesCategoriesSwitch = nullptr;

    // 样式 / 图片
    QComboBox* shapeKindCombo = nullptr;
    ColorPickButton* shapeFillButton = nullptr;
    ColorPickButton* shapeStrokeButton = nullptr;
    QDoubleSpinBox* shapeWidthSpin = nullptr;
    QDoubleSpinBox* shapeRadiusSpin = nullptr;
    QPlainTextEdit* shapeTextEdit = nullptr;
    QLabel* imageFormatLabel = nullptr;
    QLabel* imageSizeLabel = nullptr;

    // 查询
    QPlainTextEdit* querySqlEdit = nullptr;
    QPushButton* queryRunButton = nullptr;
    SwitchButton* queryAutoRefreshSwitch = nullptr;
    QComboBox* queryColumnCombo = nullptr;
    QComboBox* queryFormatCombo = nullptr;

    // 整理
    QLabel* organizeHintLabel = nullptr;
    QWidget* organizeBody = nullptr;
    QListWidget* sortLevelsList = nullptr;
    QComboBox* sortColumnCombo = nullptr;
    QComboBox* sortOrderCombo = nullptr;
    QPushButton* sortApplyButton = nullptr;
    QListWidget* filterRulesList = nullptr;
    QComboBox* filterColumnCombo = nullptr;
    QComboBox* filterOpCombo = nullptr;
    QLineEdit* filterValueEdit = nullptr;
    QComboBox* filterLogicCombo = nullptr;
    SwitchButton* filterEnabledSwitch = nullptr;
    QPushButton* filterApplyButton = nullptr;
    QPushButton* filterClearButton = nullptr;
    ConditionalRulesEditor* organizeConditionalEditor = nullptr;

    // 文稿
    QLineEdit* docTitleEdit = nullptr;
    QComboBox* localeCombo = nullptr;
    QComboBox* docCurrencyCombo = nullptr;
    QComboBox* docFontCombo = nullptr;
    QDoubleSpinBox* docFontSizeSpin = nullptr;
    SwitchButton* autoRecalcSwitch = nullptr;
    QSpinBox* jsTimeoutSpin = nullptr;
    QSpinBox* sqlTimeoutSpin = nullptr;
    QPushButton* scriptLibraryButton = nullptr;
    QPushButton* sqlWorkbenchButton = nullptr;
};

std::unordered_map<const InspectorView*, InspectorState*>& inspectorStates()
{
    static std::unordered_map<const InspectorView*, InspectorState*> map;
    return map;
}

InspectorState& st(const InspectorView* view)
{
    return *inspectorStates().at(view);
}

// The session, which the frozen header cannot store as a member.
app::DocumentSession& ses(const InspectorView* view)
{
    return *st(view).session;
}

// Which z-order change the 层级 buttons request.
enum class OrderChange { Front, Back, Forward, Backward };

} // namespace

// The private helpers of the frozen-header class: free functions over its state.
static void refreshAll(InspectorView* view);
static void refreshDocumentPage(InspectorView* view);
static void applySettings(InspectorView* view, const std::function<void(core::DocumentSettings&)>& change);
static void buildDocumentPage(InspectorView* view);
static void buildDocumentTab(InspectorView* view);
static void refreshOrganizePage(InspectorView* view);
static QString filterRuleListText(InspectorView* view, const core::Table& table, int colPos, const core::Json& rule);
static void clearFilter(InspectorView* view);
static void applyFilter(InspectorView* view);
static bool rowMatchesFilter(InspectorView* view, const core::Table& table, int rowPos,
    const std::vector<std::tuple<int, int, QString, bool>>& rules, bool logicAnd);
static void deleteFilterRule(InspectorView* view);
static void addFilterRule(InspectorView* view);
static QString filterRuleText(InspectorView* view);
static void applySort(InspectorView* view);
static void moveSortLevel(InspectorView* view, int direction);
static void deleteSortLevel(InspectorView* view);
static void addSortLevel(InspectorView* view);
static QString sortLevelText(InspectorView* view, int colPos, bool ascending);
static void fillColumnCombo(InspectorView* view, QComboBox& combo, const core::Table& table);
static core::EntityId organizeTableId(InspectorView* view);
static void buildOrganizeTab(InspectorView* view);
static void refreshQueryPages(InspectorView* view);
static void applyQueryColumnFormat(InspectorView* view);
static void applyQueryAutoRefresh(InspectorView* view, bool on);
static void applyQuerySql(InspectorView* view);
static void buildQueryPages(InspectorView* view);
static void refreshImagePage(InspectorView* view);
static void buildImagePage(InspectorView* view);
static void refreshShapePage(InspectorView* view);
static void applyShapeChange(InspectorView* view);
static void buildShapePage(InspectorView* view);
static void refreshSeriesPage(InspectorView* view);
static void applySeriesChange(InspectorView* view);
static void buildSeriesPage(InspectorView* view);
static void refreshChartPage(InspectorView* view);
static void applyChartChange(InspectorView* view);
static void buildChartPage(InspectorView* view);
static void refreshArrangePage(InspectorView* view);
static void applyOrderChange(InspectorView* view, OrderChange change);
static void applyRotation(InspectorView* view);
static void applyObjectBounds(InspectorView* view);
static void applyMerge(InspectorView* view, bool merge);
static void applyColumnWidths(InspectorView* view);
static void applyRowHeights(InspectorView* view);
static std::vector<core::EntityId> arrangeTargetIds(InspectorView* view);
static void buildArrangePage(InspectorView* view);
static void refreshTextPage(InspectorView* view);
static void applyTextBoxText(InspectorView* view);
static void applyTextStyle(InspectorView* view, const std::function<void(core::CellStyle&)>& change);
static void ensureDefaultFamilyEntry(InspectorView* view);
static void buildTextPage(InspectorView* view);
static void refreshCellPage(InspectorView* view);
static void applyCellFormat(InspectorView* view);
static core::FormatOptions collectFormatOptions(InspectorView* view);
static void loadFormatOptionDefaults(InspectorView* view);
static void updateFormatOptionRows(InspectorView* view, core::FormatKind kind);
static void buildCellPage(InspectorView* view);
static void refreshColumnPage(InspectorView* view);
static void buildColumnPage(InspectorView* view);
static void refreshTablePage(InspectorView* view);
static void applyTableStyle(InspectorView* view, int presetIndex);
static void applyTableOptions(InspectorView* view);
static void applyTableName(InspectorView* view);
static void buildTablePage(InspectorView* view);
static void rebuildFormatPages(InspectorView* view);
static void setFormatPages(InspectorView* view, const std::vector<std::pair<QString, QWidget*>>& pages);
static void buildFormatTab(InspectorView* view);
static void handleDocumentChanged(InspectorView* view);
static bool applyCommand(InspectorView* view, std::unique_ptr<app::ICommand> command);

// ---------------------------------------------------------------------------------------------
// construction
// ---------------------------------------------------------------------------------------------

InspectorView::InspectorView(app::DocumentSession& session, QWidget* parent)
    : QWidget(parent)
{
    InspectorView* view = this;
    inspectorStates().emplace(view, new InspectorState());
    InspectorState& s = st(view);
    s.session = &session;

    // The light chrome of the mockup.
    QPalette panelPalette = palette();
    panelPalette.setColor(QPalette::Window, theme().chromeFill);
    setPalette(panelPalette);
    setAutoFillBackground(true);
    setMinimumWidth(284);

    auto* layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    s.mainTabs = new QTabWidget(view);
    s.mainTabs->setObjectName("mainTabs");
    s.mainTabs->setFont(theme().sans(theme().baseFontSize));
    s.mainTabs->setDocumentMode(true);
    layout->addWidget(s.mainTabs);

    buildFormatTab(view);
    buildOrganizeTab(view);
    buildDocumentTab(view);

    QObject::connect(&ses(view), &app::DocumentSession::documentChanged, view,
        [view](const std::vector<core::DocumentChangeEvent>&) { handleDocumentChanged(view); });
    QObject::connect(&ses(view), &app::DocumentSession::documentReplaced, view, [view] {
        InspectorState& state = st(view);
        state.selection.clear();
        rebuildFormatPages(view);
        refreshAll(view);
    });

    setSelection(SelectionState{});
}

InspectorView::~InspectorView()
{
    delete inspectorStates().extract(this).mapped();
}

// ---------------------------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------------------------

static bool applyCommand(InspectorView* view, std::unique_ptr<app::ICommand> command)
{
    InspectorState& s = st(view);
    if (s.executing || command == nullptr) {
        return false;
    }
    s.executing = true;
    const bool kept = ses(view).execute(std::move(command));
    s.executing = false;
    // The command may have clamped or refused values: show the model as it is now.
    refreshAll(view);
    return kept;
}

static void handleDocumentChanged(InspectorView* view)
{
    InspectorState& s = st(view);
    if (s.executing || s.loading) {
        // A command of view view is running; it refreshes when it is done.
        return;
    }
    refreshAll(view);
}

// ---------------------------------------------------------------------------------------------
// the format tab: sub-tab bar and page set
// ---------------------------------------------------------------------------------------------

static void buildFormatTab(InspectorView* view)
{
    InspectorState& s = st(view);
    s.formatTab = new QWidget(view);
    auto* layout = new QVBoxLayout(s.formatTab);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(10);

    s.subTabBar = new QWidget(s.formatTab);
    s.subTabBar->setObjectName("subTabBar");
    s.subTabBar->setAttribute(Qt::WA_StyledBackground, true);
    s.subTabLayout = new QHBoxLayout(s.subTabBar);
    s.subTabLayout->setContentsMargins(2, 2, 2, 2);
    s.subTabLayout->setSpacing(2);
    layout->addWidget(s.subTabBar);

    s.formatStack = new QStackedWidget(s.formatTab);
    s.formatStack->setObjectName("formatStack");
    layout->addWidget(s.formatStack, 1);

    buildTablePage(view);
    buildColumnPage(view);
    buildCellPage(view);
    buildTextPage(view);
    buildArrangePage(view);
    buildChartPage(view);
    buildSeriesPage(view);
    buildShapePage(view);
    buildImagePage(view);
    buildQueryPages(view);

    s.mainTabs->addTab(s.formatTab, "格式");
}

static void setFormatPages(InspectorView* view, const std::vector<std::pair<QString, QWidget*>>& pages)
{
    InspectorState& s = st(view);
    // Take every page out of the stack; the document page has its home in
    // the 文稿 tab and is never among them.
    std::vector<QWidget*> detached;
    while (s.formatStack->count() > 0) {
        QWidget* page = s.formatStack->widget(0);
        s.formatStack->removeWidget(page);
        detached.push_back(page);
    }
    for (QWidget* page : detached) {
        page->setParent(view);
        page->hide();
    }

    // The segmented sub-tab buttons.
    while (s.subTabLayout->count() > 0) {
        QLayoutItem* item = s.subTabLayout->takeAt(0);
        if (item->widget() != nullptr) {
            item->widget()->hide();
            item->widget()->setParent(nullptr);
            item->widget()->deleteLater();
        }
        delete item;
    }
    for (std::size_t i = 0; i < pages.size(); ++i) {
        auto* button = new QToolButton(s.subTabBar);
        button->setText(pages[i].first);
        button->setObjectName(pages[i].first);
        button->setCheckable(true);
        button->setMinimumWidth(0);
        button->setFont(theme().sans(theme().chromeFontSize));
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        const int pageIndex = static_cast<int>(i);
        QObject::connect(button, &QToolButton::clicked, view, [view, pageIndex] {
            InspectorState& state = st(view);
            for (int b = 0; b < state.subTabLayout->count(); ++b) {
                if (auto* other = qobject_cast<QToolButton*>(state.subTabLayout->itemAt(b)->widget())) {
                    other->setChecked(b == pageIndex);
                }
            }
            state.formatStack->setCurrentIndex(pageIndex);
        });
        s.subTabLayout->addWidget(button);
        s.formatStack->addWidget(pages[i].second);
    }
    if (!pages.empty()) {
        if (auto* first = qobject_cast<QToolButton*>(s.subTabLayout->itemAt(0)->widget())) {
            first->setChecked(true);
        }
        s.formatStack->setCurrentIndex(0);
    }
    s.subTabBar->setVisible(pages.size() > 1);
}

static void rebuildFormatPages(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::DocumentModel& model = ses(view).model();
    std::vector<std::pair<QString, QWidget*>> pages;

    if (s.selection.isCellSelection()) {
        pages = {{"表格", s.tablePage}, {"列", s.columnPage}, {"单元格", s.cellPage}, {"文本", s.textPage},
            {"排列", s.arrangePage}};
    } else if (selectedObjectOfType<core::QueryTable>(model, s.selection) != nullptr) {
        pages = {{"查询", s.querySqlPage}, {"单元格", s.queryCellPage}, {"排列", s.arrangePage}};
    } else if (selectedObjectOfType<core::Chart>(model, s.selection) != nullptr) {
        pages = {{"图表", s.chartPage}, {"系列数据", s.seriesPage}, {"排列", s.arrangePage}};
    } else if (selectedObjectOfType<core::TextBox>(model, s.selection) != nullptr) {
        pages = {{"文本", s.textPage}, {"排列", s.arrangePage}};
    } else if (selectedObjectOfType<core::Shape>(model, s.selection) != nullptr) {
        pages = {{"样式", s.shapePage}, {"排列", s.arrangePage}};
    } else if (selectedObjectOfType<core::Image>(model, s.selection) != nullptr) {
        pages = {{"图片", s.imagePage}, {"排列", s.arrangePage}};
    } else if (!s.selection.objects.empty()) {
        // Several objects: only their arrangement.
        pages = {{"排列", s.arrangePage}};
    } else if (selectedTable(model, s.selection) != nullptr) {
        // A table picked as a whole.
        pages = {{"表格", s.tablePage}, {"排列", s.arrangePage}};
    } else {
        // Nothing selected: the document's own settings are in the 文稿 tab;
        // the format of something is set once it is selected.
        if (s.emptyPage == nullptr) {
            s.emptyPage = new QWidget(view);
            auto* layout = new QVBoxLayout(s.emptyPage);
            auto* hint = new QLabel(QString::fromUtf8("在画布上选择表格、单元格或对象后，这里显示它的格式。"), s.emptyPage);
            hint->setObjectName("formatHintLabel");
            hint->setStyleSheet("color: #6B7280; padding: 12px 4px;");
            hint->setWordWrap(true);
            hint->setTextInteractionFlags(Qt::TextSelectableByMouse);
            layout->addWidget(hint);
            layout->addStretch(1);
        }
        pages = {{"格式", s.emptyPage}};
    }
    setFormatPages(view, pages);
}

// ---------------------------------------------------------------------------------------------
// page: 表格 (the selected table)
// ---------------------------------------------------------------------------------------------

static void buildTablePage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    layout->addWidget(sectionHeading("表格", content));

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(5);
    int row = 0;
    grid->addWidget(fieldLabel("名称", content), row, 0);
    s.tableNameEdit = new QLineEdit(content);
    s.tableNameEdit->setObjectName("tableNameEdit");
    grid->addWidget(s.tableNameEdit, row++, 1);
    // Every table has exactly one header row, row 0: nothing to set there.
    grid->addWidget(fieldLabel("表尾行", content), row, 0);
    s.footerRowsSpin = new QSpinBox(content);
    s.footerRowsSpin->setObjectName("footerRowsSpin");
    s.footerRowsSpin->setRange(0, core::Table::kMaxFooterRows);
    s.footerRowsSpin->setAlignment(Qt::AlignCenter);
    grid->addWidget(wrapStepper(s.footerRowsSpin, content), row++, 1);
    layout->addLayout(grid);

    auto* switches = new QGridLayout;
    switches->setHorizontalSpacing(8);
    switches->setVerticalSpacing(5);
    int switchRow = 0;
    const auto addSwitch = [view, content, &switches, &switchRow](const QString& label, const char* name) {
        switches->addWidget(fieldLabel(label, content), switchRow, 0);
        auto* toggle = new SwitchButton(content);
        toggle->setObjectName(name);
        switches->addWidget(toggle, switchRow, 1, Qt::AlignRight);
        switchRow++;
        return toggle;
    };
    s.showTitleSwitch = addSwitch("表格名称", "showTitleSwitch");
    s.alternatingSwitch = addSwitch("交替行颜色", "alternatingSwitch");
    s.freezeRowsSwitch = addSwitch("冻结标题行", "freezeRowsSwitch");
    layout->addLayout(switches);

    layout->addWidget(sectionHeading("网格选项", content));
    auto* gridlines = new QGridLayout;
    gridlines->addWidget(fieldLabel("水平", content), 0, 0);
    s.gridHSwitch = new SwitchButton(content);
    s.gridHSwitch->setObjectName("gridHSwitch");
    gridlines->addWidget(s.gridHSwitch, 0, 1, Qt::AlignRight);
    gridlines->addWidget(fieldLabel("垂直", content), 1, 0);
    s.gridVSwitch = new SwitchButton(content);
    s.gridVSwitch->setObjectName("gridVSwitch");
    gridlines->addWidget(s.gridVSwitch, 1, 1, Qt::AlignRight);
    layout->addLayout(gridlines);

    layout->addWidget(sectionHeading("表格样式", content));
    auto* gallery = new QGridLayout;
    gallery->setSpacing(6);
    const auto& presets = core::tableStylePresets();
    for (std::size_t i = 0; i < presets.size(); ++i) {
        auto* thumb = new StyleThumbButton(QString::fromStdString(presets[i].name), presets[i].theme, content);
        gallery->addWidget(thumb, static_cast<int>(i / kColumnCount), static_cast<int>(i % kColumnCount));
        s.styleThumbs.push_back(thumb);
        QObject::connect(thumb, &StyleThumbButton::clicked, view, [view, i] { applyTableStyle(view, static_cast<int>(i)); });
    }
    layout->addLayout(gallery);
    layout->addStretch(1);

    s.tablePage = makeScroller(content);

    QObject::connect(s.tableNameEdit, &QLineEdit::editingFinished, view, [view] { applyTableName(view); });
    QObject::connect(s.footerRowsSpin, &QSpinBox::valueChanged, view, [view] { applyTableOptions(view); });
    QObject::connect(s.showTitleSwitch, &SwitchButton::toggled, view, [view] { applyTableOptions(view); });
    QObject::connect(s.alternatingSwitch, &SwitchButton::toggled, view, [view] { applyTableOptions(view); });
    QObject::connect(s.freezeRowsSwitch, &SwitchButton::toggled, view, [view] { applyTableOptions(view); });
    QObject::connect(s.gridHSwitch, &SwitchButton::toggled, view, [view] { applyTableOptions(view); });
    QObject::connect(s.gridVSwitch, &SwitchButton::toggled, view, [view] { applyTableOptions(view); });
}

static void applyTableName(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    if (table == nullptr || s.loading || s.executing) {
        return;
    }
    const std::string name = s.tableNameEdit->text().toStdString();
    if (name == table->name()) {
        return;
    }
    applyCommand(view, std::make_unique<app::RenameObjectCommand>(table->id(), name));
}

static void applyTableOptions(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    if (table == nullptr || s.loading || s.executing) {
        return;
    }
    core::Table::Options options = table->options;
    options.footerRows = s.footerRowsSpin->value();
    options.showTitle = s.showTitleSwitch->isChecked();
    options.alternatingRows = s.alternatingSwitch->isChecked();
    options.freezeHeaderRows = s.freezeRowsSwitch->isChecked();
    options.theme.showHorizontalGrid = s.gridHSwitch->isChecked();
    options.theme.showVerticalGrid = s.gridVSwitch->isChecked();
    applyCommand(view, std::make_unique<app::SetTableOptionsCommand>(table->id(), options));
}

static void applyTableStyle(InspectorView* view, int presetIndex)
{
    InspectorState& s = st(view);
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    const auto& presets = core::tableStylePresets();
    if (table == nullptr || presetIndex < 0 || presetIndex >= static_cast<int>(presets.size())) {
        return;
    }
    core::Table::Options options = table->options;
    options.theme = presets[static_cast<std::size_t>(presetIndex)].theme;
    applyCommand(view, std::make_unique<app::SetTableOptionsCommand>(table->id(), options));
}

static void refreshTablePage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    s.tablePage->setEnabled(table != nullptr);
    if (table != nullptr) {
        const core::Table::Options& options = table->options;
        s.tableNameEdit->setText(QString::fromStdString(table->name()));
        s.footerRowsSpin->setValue(options.footerRows);
        s.showTitleSwitch->setChecked(options.showTitle);
        s.alternatingSwitch->setChecked(options.alternatingRows);
        s.freezeRowsSwitch->setChecked(options.freezeHeaderRows);
        s.gridHSwitch->setChecked(options.theme.showHorizontalGrid);
        s.gridVSwitch->setChecked(options.theme.showVerticalGrid);

        // The thumbnail whose style matches the table is the checked one.
        int matched = -1;
        const auto& presets = core::tableStylePresets();
        for (std::size_t i = 0; i < presets.size(); ++i) {
            if (presets[i].theme == options.theme) {
                matched = static_cast<int>(i);
                break;
            }
        }
        for (std::size_t i = 0; i < s.styleThumbs.size(); ++i) {
            s.styleThumbs[i]->setChecked(static_cast<int>(i) == matched);
        }
    } else {
        s.tableNameEdit->clear();
    }
}

// ---------------------------------------------------------------------------------------------
// page: 列 (the formula of the selected column; a formula is a property of the column, doc 04 section 2.1)
// ---------------------------------------------------------------------------------------------

// The one selected column of the selected table, or -1 (several columns, or none).
static int selectedColumn(const core::DocumentModel& model, const SelectionState& selection)
{
    const core::Table* table = selectedTable(model, selection);
    if (table == nullptr || !selection.cells.has_value() || selection.cells->colCount() != 1) {
        return -1;
    }
    const int col = selection.cells->normalized().col1;
    return col >= 0 && col < table->colCount() ? col : -1;
}

static void buildColumnPage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    layout->addWidget(sectionHeading("列公式", content));
    s.columnFormulaLabel = new QLabel(content);
    s.columnFormulaLabel->setObjectName("columnFormulaLabel");
    layout->addWidget(s.columnFormulaLabel);
    s.columnFormulaText = new QPlainTextEdit(content);
    s.columnFormulaText->setObjectName("columnFormulaText");
    s.columnFormulaText->setReadOnly(true);
    s.columnFormulaText->setFont(theme().monospace(theme().chromeFontSize));
    s.columnFormulaText->setFixedHeight(74);
    layout->addWidget(s.columnFormulaText);
    auto* hint = new QLabel(QString::fromUtf8("列公式属于整列：对它的每个数据行各计算一次，数据行里不能再手动填值。"), content);
    hint->setStyleSheet("color: #6B7280;");
    hint->setFont(theme().sans(theme().chromeFontSize));
    hint->setWordWrap(true);
    layout->addWidget(hint);

    auto* buttons = new QHBoxLayout;
    s.columnFormulaEditButton = new QPushButton(QString::fromUtf8("编辑列公式…"), content);
    s.columnFormulaEditButton->setObjectName("columnFormulaEditButton");
    buttons->addWidget(s.columnFormulaEditButton);
    s.columnFormulaClearButton = new QPushButton(QString::fromUtf8("清除列公式"), content);
    s.columnFormulaClearButton->setObjectName("columnFormulaClearButton");
    buttons->addWidget(s.columnFormulaClearButton);
    layout->addLayout(buttons);
    layout->addStretch(1);

    s.columnPage = makeScroller(content);

    // The formula is edited in the floating editor of the canvas.
    QObject::connect(s.columnFormulaEditButton, &QPushButton::clicked, view, [view] {
        InspectorState& state = st(view);
        const core::Table* table = selectedTable(ses(view).model(), state.selection);
        const int col = selectedColumn(ses(view).model(), state.selection);
        if (table != nullptr && col >= 0) {
            emit view->columnFormulaRequested(table->id(), col);
        }
    });
    // A column without a formula is a data column again.
    QObject::connect(s.columnFormulaClearButton, &QPushButton::clicked, view, [view] {
        InspectorState& state = st(view);
        if (state.loading || state.executing) {
            return;
        }
        const core::Table* table = selectedTable(ses(view).model(), state.selection);
        const int col = selectedColumn(ses(view).model(), state.selection);
        if (table == nullptr || col < 0) {
            return;
        }
        const core::Table::Column& column = table->cols[static_cast<std::size_t>(col)];
        if (column.isFormula()) {
            applyCommand(view, std::make_unique<app::SetColumnFormulaCommand>(core::ColumnKey{table->id(), column.id},
                std::string()));
        }
    });
}

static void refreshColumnPage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::DocumentModel& model = ses(view).model();
    const core::Table* table = selectedTable(model, s.selection);
    const int col = selectedColumn(model, s.selection);
    const bool one = table != nullptr && col >= 0;
    s.columnPage->setEnabled(one);
    s.columnFormulaEditButton->setEnabled(one);
    s.columnFormulaClearButton->setEnabled(false);
    if (!one) {
        s.columnFormulaLabel->setText(table != nullptr ? QString::fromUtf8("选择了多列：只选择一列可以设置它的列公式")
                                                       : QString());
        s.columnFormulaText->clear();
        return;
    }
    const core::Table::Column& column = table->cols[static_cast<std::size_t>(col)];
    QString label = QString::fromUtf8("列 %1").arg(QString::fromStdString(core::columnLabel(col)));
    const std::string title = table->columnTitle(col);
    if (!title.empty()) {
        label += QString::fromUtf8("（") + QString::fromStdString(title) + QString::fromUtf8("）");
    }
    s.columnFormulaLabel->setText(label);
    // The formula as it reads right now; a data column says so.
    s.columnFormulaText->setPlainText(column.isFormula()
            ? QString::fromUtf8("=") + QString::fromStdString(ses(view).formulas().renderSource(
                  core::ColumnKey{table->id(), column.id}))
            : QString::fromUtf8("（普通数据列，没有列公式）"));
    s.columnFormulaClearButton->setEnabled(column.isFormula());
}

// ---------------------------------------------------------------------------------------------
// page: 单元格 (data format of the selected cells)
// ---------------------------------------------------------------------------------------------

static void buildCellPage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    layout->addWidget(sectionHeading("数据格式", content));
    auto* kindRow = new QHBoxLayout;
    kindRow->addWidget(fieldLabel("格式", content));
    s.formatKindCombo = new QComboBox(content);
    s.formatKindCombo->setObjectName("formatKindCombo");
    for (int kind = 0; kind <= static_cast<int>(core::FormatKind::Popup); ++kind) {
        const auto formatKind = static_cast<core::FormatKind>(kind);
        s.formatKindCombo->addItem(QString::fromUtf8(core::formatKindLabel(formatKind)), kind);
    }
    kindRow->addWidget(s.formatKindCombo, 1);
    layout->addLayout(kindRow);

    // The option rows a format kind shows.
    auto* options = new QVBoxLayout;
    options->setSpacing(5);
    const auto optionRow = [content, &options](QHBoxLayout** row, const QString& label, QWidget* control) {
        auto* layoutRow = new QHBoxLayout;
        layoutRow->addWidget(fieldLabel(label, content));
        layoutRow->addWidget(control, 1);
        options->addLayout(layoutRow);
        *row = layoutRow;
    };

    s.decimalsSpin = new QSpinBox(content);
    s.decimalsSpin->setObjectName("decimalsSpin");
    s.decimalsSpin->setRange(-1, 8);
    s.decimalsSpin->setSpecialValueText("自动");
    s.decimalsSpin->setAlignment(Qt::AlignCenter);
    optionRow(&s.decimalsRow, "小数位数", s.decimalsSpin);

    s.thousandsSwitch = new SwitchButton(content);
    s.thousandsSwitch->setObjectName("thousandsSwitch");
    optionRow(&s.thousandsRow, "千位分隔", s.thousandsSwitch);

    s.scientificSwitch = new SwitchButton(content);
    s.scientificSwitch->setObjectName("scientificSwitch");
    optionRow(&s.scientificRow, "科学计数", s.scientificSwitch);

    auto* negatives = new QWidget(content);
    auto* negativesLayout = new QHBoxLayout(negatives);
    negativesLayout->setContentsMargins(0, 0, 0, 0);
    negativesLayout->addWidget(fieldLabel("红字", negatives));
    s.negRedSwitch = new SwitchButton(negatives);
    s.negRedSwitch->setObjectName("negRedSwitch");
    negativesLayout->addWidget(s.negRedSwitch);
    negativesLayout->addSpacing(10);
    negativesLayout->addWidget(fieldLabel("括号", negatives));
    s.negParensSwitch = new SwitchButton(negatives);
    s.negParensSwitch->setObjectName("negParensSwitch");
    negativesLayout->addWidget(s.negParensSwitch);
    negativesLayout->addStretch(1);
    optionRow(&s.negativesRow, "负数", negatives);

    s.currencyCombo = new QComboBox(content);
    s.currencyCombo->setObjectName("currencyCombo");
    for (const char* code : {"CNY", "USD", "EUR", "JPY", "GBP", "HKD"}) {
        s.currencyCombo->addItem(code);
    }
    optionRow(&s.currencyRow, "币种", s.currencyCombo);

    auto* patterns = new QWidget(content);
    auto* patternsLayout = new QHBoxLayout(patterns);
    patternsLayout->setContentsMargins(0, 0, 0, 0);
    patternsLayout->addWidget(fieldLabel("日期", patterns));
    s.datePatternEdit = new QLineEdit(patterns);
    s.datePatternEdit->setObjectName("datePatternEdit");
    s.datePatternEdit->setPlaceholderText("yyyy-MM-dd");
    patternsLayout->addWidget(s.datePatternEdit, 1);
    patternsLayout->addWidget(fieldLabel("时间", patterns));
    s.timePatternEdit = new QLineEdit(patterns);
    s.timePatternEdit->setObjectName("timePatternEdit");
    s.timePatternEdit->setPlaceholderText("HH:mm");
    patternsLayout->addWidget(s.timePatternEdit, 1);
    optionRow(&s.patternsRow, "样式", patterns);

    s.minSpin = new QDoubleSpinBox(content);
    s.minSpin->setObjectName("minSpin");
    s.minSpin->setRange(-1e9, 1e9);
    s.minSpin->setDecimals(2);
    s.maxSpin = new QDoubleSpinBox(content);
    s.maxSpin->setObjectName("maxSpin");
    s.maxSpin->setRange(-1e9, 1e9);
    s.maxSpin->setDecimals(2);
    s.stepSpin = new QDoubleSpinBox(content);
    s.stepSpin->setObjectName("stepSpin");
    s.stepSpin->setRange(0.01, 1e6);
    s.stepSpin->setDecimals(2);
    auto* bounds = new QWidget(content);
    auto* boundsLayout = new QHBoxLayout(bounds);
    boundsLayout->setContentsMargins(0, 0, 0, 0);
    boundsLayout->addWidget(fieldLabel("最小", bounds));
    boundsLayout->addWidget(s.minSpin, 1);
    boundsLayout->addWidget(fieldLabel("最大", bounds));
    boundsLayout->addWidget(s.maxSpin, 1);
    boundsLayout->addWidget(fieldLabel("步长", bounds));
    boundsLayout->addWidget(s.stepSpin, 1);
    optionRow(&s.boundsRow, "范围", bounds);

    s.popupOptionsEdit = new QPlainTextEdit(content);
    s.popupOptionsEdit->setObjectName("popupOptionsEdit");
    s.popupOptionsEdit->setPlaceholderText("每行一个选项");
    s.popupOptionsEdit->setMaximumHeight(64);
    optionRow(&s.popupRow, "弹出菜单选项", s.popupOptionsEdit);

    layout->addLayout(options);
    layout->addSpacing(8);
    // ConditionalRulesEditor includes its own "条件高亮" section heading.
    s.conditionalEditor = new ConditionalRulesEditor(ses(view), content);
    layout->addWidget(s.conditionalEditor);
    layout->addStretch(1);

    s.cellPage = makeScroller(content);

    QObject::connect(s.formatKindCombo, &QComboBox::currentIndexChanged, view, [view] {
        InspectorState& state = st(view);
        if (state.loading || state.executing) {
            return;
        }
        loadFormatOptionDefaults(view);
        applyCellFormat(view);
    });
    const auto apply = [view] { applyCellFormat(view); };
    QObject::connect(s.decimalsSpin, &QSpinBox::valueChanged, view, apply);
    QObject::connect(s.thousandsSwitch, &SwitchButton::toggled, view, apply);
    QObject::connect(s.scientificSwitch, &SwitchButton::toggled, view, apply);
    QObject::connect(s.negRedSwitch, &SwitchButton::toggled, view, apply);
    QObject::connect(s.negParensSwitch, &SwitchButton::toggled, view, apply);
    QObject::connect(s.currencyCombo, &QComboBox::currentIndexChanged, view, apply);
    QObject::connect(s.datePatternEdit, &QLineEdit::textEdited, view, apply);
    QObject::connect(s.timePatternEdit, &QLineEdit::textEdited, view, apply);
    QObject::connect(s.minSpin, &QDoubleSpinBox::valueChanged, view, apply);
    QObject::connect(s.maxSpin, &QDoubleSpinBox::valueChanged, view, apply);
    QObject::connect(s.stepSpin, &QDoubleSpinBox::valueChanged, view, apply);
    QObject::connect(s.popupOptionsEdit, &QPlainTextEdit::textChanged, view, apply);
}

// Which option rows a format kind shows (rows hold a label at 0 and the
// control at 1).
static void updateFormatOptionRows(InspectorView* view, core::FormatKind kind)
{
    InspectorState& s = st(view);
    const bool numberish =
        kind == core::FormatKind::Number || kind == core::FormatKind::Currency || kind == core::FormatKind::Percent;
    const auto show = [](QHBoxLayout* row, bool visible) {
        row->itemAt(0)->widget()->setVisible(visible);
        row->itemAt(1)->widget()->setVisible(visible);
    };
    show(s.decimalsRow, numberish);
    show(s.thousandsRow, numberish);
    show(s.scientificRow, kind == core::FormatKind::Number);
    show(s.negativesRow, numberish);
    show(s.currencyRow, kind == core::FormatKind::Currency);
    show(s.patternsRow, kind == core::FormatKind::DateTime);
    show(s.boundsRow, kind == core::FormatKind::Slider || kind == core::FormatKind::Stepper || kind == core::FormatKind::StarRating);
    show(s.popupRow, kind == core::FormatKind::Popup);
}

// Puts the defaults of the chosen kind into the option widgets (before they
// are applied to the cells).
static void loadFormatOptionDefaults(InspectorView* view)
{
    InspectorState& s = st(view);
    const auto kind = static_cast<core::FormatKind>(s.formatKindCombo->currentData().toInt());
    const core::FormatOptions defaults = core::CellFormat::defaultsFor(kind).options;
    s.loading = true;
    s.decimalsSpin->setValue(defaults.decimals);
    s.thousandsSwitch->setChecked(defaults.thousandsSep);
    s.scientificSwitch->setChecked(defaults.scientific);
    s.negRedSwitch->setChecked(defaults.negativeInRed);
    s.negParensSwitch->setChecked(defaults.negativeInParens);
    s.currencyCombo->setCurrentText(QString::fromStdString(defaults.currencyCode));
    s.datePatternEdit->setText(QString::fromStdString(defaults.datePattern));
    s.timePatternEdit->setText(QString::fromStdString(defaults.timePattern));
    s.minSpin->setValue(defaults.min);
    s.maxSpin->setValue(defaults.max);
    s.stepSpin->setValue(defaults.step);
    s.popupOptionsEdit->clear();
    s.loading = false;
    updateFormatOptionRows(view, kind);
}

static core::FormatOptions collectFormatOptions(InspectorView* view)
{
    InspectorState& s = st(view);
    const auto kind = static_cast<core::FormatKind>(s.formatKindCombo->currentData().toInt());
    core::FormatOptions options = core::CellFormat::defaultsFor(kind).options;
    if (kind == core::FormatKind::Number || kind == core::FormatKind::Currency || kind == core::FormatKind::Percent
        || kind == core::FormatKind::Duration) {
        options.decimals = s.decimalsSpin->value();
    }
    if (kind == core::FormatKind::Number || kind == core::FormatKind::Currency || kind == core::FormatKind::Percent) {
        options.thousandsSep = s.thousandsSwitch->isChecked();
        options.negativeInRed = s.negRedSwitch->isChecked();
        options.negativeInParens = s.negParensSwitch->isChecked();
    }
    if (kind == core::FormatKind::Number) {
        options.scientific = s.scientificSwitch->isChecked();
    }
    if (kind == core::FormatKind::Currency) {
        options.currencyCode = s.currencyCombo->currentText().toStdString();
    }
    if (kind == core::FormatKind::DateTime) {
        options.datePattern = s.datePatternEdit->text().toStdString();
        options.timePattern = s.timePatternEdit->text().toStdString();
    }
    if (kind == core::FormatKind::Slider || kind == core::FormatKind::Stepper || kind == core::FormatKind::StarRating) {
        options.min = s.minSpin->value();
        options.max = s.maxSpin->value();
        options.step = s.stepSpin->value();
    }
    if (kind == core::FormatKind::Popup) {
        const QStringList lines = rowsOfLines(*s.popupOptionsEdit);
        for (const QString& line : lines) {
            options.popupOptions.push_back(line.toStdString());
        }
    }
    return options;
}

static void applyCellFormat(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    if (table == nullptr || !s.selection.cells.has_value() || s.loading || s.executing) {
        return;
    }
    const CellRange range = s.selection.cells->normalized();
    const std::vector<core::CellKey> keys = selectionKeys(*table, range);
    if (keys.empty()) {
        return;
    }
    const core::CellFormat format =
        core::CellFormat::of(static_cast<core::FormatKind>(s.formatKindCombo->currentData().toInt()), collectFormatOptions(view));
    const std::int32_t formatId = ses(view).model().internFormat(format);
    applyCommand(view, std::make_unique<app::SetCellStylesCommand>(keys, -1, formatId));
}

static void refreshCellPage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    const bool hasCells = table != nullptr && s.selection.cells.has_value();
    s.cellPage->setEnabled(hasCells);
    s.conditionalEditor->setTable(hasCells ? table->id() : core::kInvalidId);
    s.conditionalEditor->setCellSelection(s.selection.cells);
    if (hasCells) {
        // The format of the current cell stands for the selection.
        const CellRange range = s.selection.cells->normalized();
        const core::Cell* cell = table->cell(table->rowIdAt(range.row1), table->colIdAt(range.col1));
        const std::int32_t formatId = cell != nullptr ? cell->formatId : 0;
        const core::CellFormat* format = ses(view).model().formats().find(formatId);
        const auto kind = format != nullptr ? format->kind : core::FormatKind::Auto;
        const int index = s.formatKindCombo->findData(static_cast<int>(kind));
        s.formatKindCombo->setCurrentIndex(index >= 0 ? index : 0);
        updateFormatOptionRows(view, kind);
        const core::FormatOptions& options = format != nullptr ? format->options : core::FormatOptions{};
        s.decimalsSpin->setValue(options.decimals);
        s.thousandsSwitch->setChecked(options.thousandsSep);
        s.scientificSwitch->setChecked(options.scientific);
        s.negRedSwitch->setChecked(options.negativeInRed);
        s.negParensSwitch->setChecked(options.negativeInParens);
        s.currencyCombo->setCurrentText(QString::fromStdString(options.currencyCode));
        s.datePatternEdit->setText(QString::fromStdString(options.datePattern));
        s.timePatternEdit->setText(QString::fromStdString(options.timePattern));
        s.minSpin->setValue(options.min);
        s.maxSpin->setValue(options.max);
        s.stepSpin->setValue(options.step);
        QStringList lines;
        for (const std::string& option : options.popupOptions) {
            lines << QString::fromStdString(option);
        }
        const QString joined = lines.join('\n');
        if (s.popupOptionsEdit->toPlainText() != joined) {
            s.popupOptionsEdit->setPlainText(joined);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// page: 文本 (text of the selected cells or text box)
// ---------------------------------------------------------------------------------------------

static void buildTextPage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    layout->addWidget(sectionHeading("文本", content));

    // The content of a text box (hidden while cells are selected).
    s.textBoxContent = new QPlainTextEdit(content);
    s.textBoxContent->setObjectName("textBoxContent");
    s.textBoxContent->setPlaceholderText("文字");
    s.textBoxContent->setMaximumHeight(96);
    layout->addWidget(s.textBoxContent);

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(5);
    int row = 0;
    grid->addWidget(fieldLabel("字体", content), row, 0);
    s.fontFamilyCombo = new QComboBox(content);
    s.fontFamilyCombo->setObjectName("fontFamilyCombo");
    s.fontFamilyCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    s.fontFamilyCombo->setMinimumContentsLength(8);
    s.fontFamilyCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    s.fontFamilyCombo->addItems(QFontDatabase::families());
    grid->setColumnStretch(1, 1);
    grid->addWidget(s.fontFamilyCombo, row++, 1);
    grid->addWidget(fieldLabel("字号", content), row, 0);
    s.fontSizeSpin = new QDoubleSpinBox(content);
    s.fontSizeSpin->setObjectName("fontSizeSpin");
    s.fontSizeSpin->setRange(1.0, 200.0);
    s.fontSizeSpin->setDecimals(1);
    s.fontSizeSpin->setSingleStep(1.0);
    grid->addWidget(s.fontSizeSpin, row++, 1);
    grid->addWidget(fieldLabel("对齐", content), row, 0);
    auto* aligns = new QWidget(content);
    auto* alignsLayout = new QHBoxLayout(aligns);
    alignsLayout->setContentsMargins(0, 0, 0, 0);
    alignsLayout->addWidget(fieldLabel("水平", aligns));
    s.hAlignCombo = new QComboBox(aligns);
    s.hAlignCombo->setObjectName("hAlignCombo");
    s.hAlignCombo->addItem("左对齐");
    s.hAlignCombo->addItem("居中");
    s.hAlignCombo->addItem("右对齐");
    alignsLayout->addWidget(s.hAlignCombo, 1);
    alignsLayout->addWidget(fieldLabel("垂直", aligns));
    s.vAlignCombo = new QComboBox(aligns);
    s.vAlignCombo->setObjectName("vAlignCombo");
    s.vAlignCombo->addItem("顶部");
    s.vAlignCombo->addItem("居中");
    s.vAlignCombo->addItem("底部");
    alignsLayout->addWidget(s.vAlignCombo, 1);
    grid->addWidget(aligns, row++, 1);
    grid->addWidget(fieldLabel("自动换行", content), row, 0);
    s.wrapSwitch = new SwitchButton(content);
    s.wrapSwitch->setObjectName("wrapSwitch");
    grid->addWidget(s.wrapSwitch, row, 1, Qt::AlignRight);
    layout->addLayout(grid);

    // The style toggles: B / I / U / S and the text colour.
    auto* toggles = new QHBoxLayout;
    toggles->setSpacing(2);
    const auto addToggle = [content, &toggles](const char* name, const QString& text, const QFont& font) {
        auto* button = new QToolButton(content);
        button->setObjectName(name);
        button->setText(text);
        button->setCheckable(true);
        button->setFont(font);
        button->setMinimumSize(28, 24);
        toggles->addWidget(button);
        return button;
    };
    s.boldToggle = addToggle("boldToggle", "B", theme().sans(theme().baseFontSize, QFont::DemiBold));
    s.italicToggle = addToggle("italicToggle", "I", theme().sans(theme().baseFontSize, QFont::Normal));
    {
        QFont italic = s.italicToggle->font();
        italic.setItalic(true);
        s.italicToggle->setFont(italic);
    }
    s.underlineToggle = addToggle("underlineToggle", "U", theme().sans(theme().baseFontSize));
    {
        QFont underlined = s.underlineToggle->font();
        underlined.setUnderline(true);
        s.underlineToggle->setFont(underlined);
    }
    s.strikeToggle = addToggle("strikeToggle", "S", theme().sans(theme().baseFontSize));
    {
        QFont strike = s.strikeToggle->font();
        strike.setStrikeOut(true);
        s.strikeToggle->setFont(strike);
    }
    toggles->addSpacing(8);
    toggles->addWidget(fieldLabel("文字颜色", content));
    s.textColorButton = new ColorPickButton(content);
    s.textColorButton->setObjectName("textColorButton");
    toggles->addWidget(s.textColorButton);
    toggles->addStretch(1);
    layout->addLayout(toggles);
    layout->addStretch(1);

    s.textPage = makeScroller(content);

    // One code path: cells get an interned style, the text box a replace command.
    const auto apply = [view](const std::function<void(core::CellStyle&)>& change) { applyTextStyle(view, change); };
    QObject::connect(s.boldToggle, &QToolButton::clicked, view, [apply](bool checked) {
        apply([checked](core::CellStyle& style) { style.bold = checked; });
    });
    QObject::connect(s.italicToggle, &QToolButton::clicked, view, [apply](bool checked) {
        apply([checked](core::CellStyle& style) { style.italic = checked; });
    });
    QObject::connect(s.underlineToggle, &QToolButton::clicked, view, [apply](bool checked) {
        apply([checked](core::CellStyle& style) { style.underline = checked; });
    });
    QObject::connect(s.strikeToggle, &QToolButton::clicked, view, [apply](bool checked) {
        apply([checked](core::CellStyle& style) { style.strike = checked; });
    });
    QObject::connect(s.textColorButton, &ColorPickButton::colorPicked, view, [apply](const QColor& color) {
        apply([color](core::CellStyle& style) { style.textColor = color.name(QColor::HexRgb).toStdString(); });
    });
    QObject::connect(s.hAlignCombo, &QComboBox::currentIndexChanged, view, [apply](int index) {
        const core::HAlign align = index == 1 ? core::HAlign::Center : (index == 2 ? core::HAlign::Right : core::HAlign::Left);
        apply([align](core::CellStyle& style) { style.hAlign = align; });
    });
    QObject::connect(s.vAlignCombo, &QComboBox::currentIndexChanged, view, [apply](int index) {
        const core::VAlign align = index == 1 ? core::VAlign::Middle : (index == 2 ? core::VAlign::Bottom : core::VAlign::Top);
        apply([align](core::CellStyle& style) { style.vAlign = align; });
    });
    QObject::connect(s.wrapSwitch, &SwitchButton::toggled, view, [apply](bool checked) {
        apply([checked](core::CellStyle& style) { style.wrapText = checked; });
    });
    QObject::connect(s.fontSizeSpin, &QDoubleSpinBox::valueChanged, view, [apply, view](double value) {
        InspectorState& state = st(view);
        if (state.loading) {
            return;
        }
        apply([value](core::CellStyle& style) { style.fontSize = value; });
    });
    QObject::connect(s.fontFamilyCombo, &QComboBox::activated, view, [view](int index) {
        if (index < 0 || st(view).loading) {
            return;
        }
        const QVariant inherit = st(view).fontFamilyCombo->itemData(index);
        if (inherit.toBool()) {
            // "文稿默认": the family inherits again.
            applyTextStyle(view, [](core::CellStyle& style) { style.fontFamily.clear(); });
        } else {
            const QString family = st(view).fontFamilyCombo->itemText(index);
            applyTextStyle(view, [family](core::CellStyle& style) { style.fontFamily = family.toStdString(); });
        }
    });
    QObject::connect(s.textBoxContent, &QPlainTextEdit::textChanged, view, [view] { applyTextBoxText(view); });
}

// One family that means "inherit from the document" at the top of the combo.
static void ensureDefaultFamilyEntry(InspectorView* view)
{
    InspectorState& s = st(view);
    if (s.fontFamilyCombo->count() == 0 || !s.fontFamilyCombo->itemData(0).toBool()) {
        s.fontFamilyCombo->insertItem(0, "文稿默认", true);
    }
}

static void applyTextStyle(InspectorView* view, const std::function<void(core::CellStyle&)>& change)
{
    InspectorState& s = st(view);
    if (s.loading || s.executing) {
        return;
    }
    if (const core::TextBox* box = selectedObjectOfType<core::TextBox>(ses(view).model(), s.selection)) {
        // The text box carries its own text fields: one replace command.
        auto replacement = box->clone();
        core::CellStyle style = styleOfTextBox(*box);
        change(style);
        writeStyleIntoTextBox(style, *static_cast<core::TextBox*>(replacement.get()));
        applyCommand(view, std::make_unique<app::ReplaceObjectCommand>(std::move(replacement)));
        return;
    }
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    if (table == nullptr || !s.selection.cells.has_value()) {
        return;
    }
    const CellRange range = s.selection.cells->normalized();
    if (range.row1 < 0 || range.row1 >= table->rowCount() || range.col1 < 0 || range.col1 >= table->colCount()) {
        return;
    }
    // What the current cell shows decides what the toggle means for the selection.
    core::CellStyle style = composeStyle(ses(view).model(), *table, s.selection.currentRow, s.selection.currentCol);
    change(style);
    const std::int32_t styleId = ses(view).model().internStyle(style);
    applyCommand(view, std::make_unique<app::SetCellStylesCommand>(selectionKeys(*table, range), styleId, -1));
}

static void applyTextBoxText(InspectorView* view)
{
    InspectorState& s = st(view);
    if (s.loading || s.executing) {
        return;
    }
    if (const core::TextBox* box = selectedObjectOfType<core::TextBox>(ses(view).model(), s.selection)) {
        auto replacement = box->clone();
        static_cast<core::TextBox*>(replacement.get())->text = s.textBoxContent->toPlainText().toStdString();
        applyCommand(view, std::make_unique<app::ReplaceObjectCommand>(std::move(replacement)));
    }
}

static void refreshTextPage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::DocumentModel& model = ses(view).model();
    const core::TextBox* box = selectedObjectOfType<core::TextBox>(model, s.selection);
    const core::Table* table = selectedTable(model, s.selection);
    const bool hasCells = table != nullptr && s.selection.cells.has_value();
    s.textPage->setEnabled(hasCells || box != nullptr);
    s.textBoxContent->setVisible(box != nullptr);
    ensureDefaultFamilyEntry(view);

    // What the selection shows right now.
    core::CellStyle style;
    QString boxText;
    if (box != nullptr) {
        style = styleOfTextBox(*box);
        boxText = QString::fromStdString(box->text);
    } else if (hasCells && s.selection.currentRow >= 0 && s.selection.currentRow < table->rowCount()
        && s.selection.currentCol >= 0 && s.selection.currentCol < table->colCount()) {
        style = composeStyle(model, *table, s.selection.currentRow, s.selection.currentCol);
    }

    if (s.textBoxContent->toPlainText() != boxText) {
        s.textBoxContent->setPlainText(boxText);
    }
    if (!style.fontFamily.empty()) {
        int index = s.fontFamilyCombo->findText(QString::fromStdString(style.fontFamily));
        if (index < 0) {
            s.fontFamilyCombo->insertItem(1, QString::fromStdString(style.fontFamily));
            index = 1;
        }
        s.fontFamilyCombo->setCurrentIndex(index);
    } else {
        s.fontFamilyCombo->setCurrentIndex(0);
    }
    s.fontSizeSpin->setValue(style.fontSize > 0.0 ? style.fontSize : model.settings().defaultFontSize);
    s.boldToggle->setChecked(style.bold);
    s.italicToggle->setChecked(style.italic);
    s.underlineToggle->setChecked(style.underline);
    s.strikeToggle->setChecked(style.strike);
    s.textColorButton->setColor(style.textColor.empty() ? QColor("#1D2433") : QColor(QString::fromStdString(style.textColor)));
    s.hAlignCombo->setCurrentIndex(style.hAlign == core::HAlign::Center ? 1 : (style.hAlign == core::HAlign::Right ? 2 : 0));
    s.vAlignCombo->setCurrentIndex(style.vAlign == core::VAlign::Top ? 0 : (style.vAlign == core::VAlign::Bottom ? 2 : 1));
    s.wrapSwitch->setChecked(style.wrapText);
}

// ---------------------------------------------------------------------------------------------
// page: 排列 (row/column sizes, merge and the arrangement of whole objects)
// ---------------------------------------------------------------------------------------------

static void buildArrangePage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    // --- rows and columns of the cell selection ---
    s.cellGroup = new QWidget(content);
    auto* cellLayout = new QVBoxLayout(s.cellGroup);
    cellLayout->setContentsMargins(0, 0, 0, 0);
    cellLayout->setSpacing(6);
    cellLayout->addWidget(sectionHeading("行与列", s.cellGroup));
    auto* sizes = new QGridLayout;
    sizes->addWidget(fieldLabel("行高", s.cellGroup), 0, 0);
    s.rowHeightSpin = new QDoubleSpinBox(s.cellGroup);
    s.rowHeightSpin->setObjectName("rowHeightSpin");
    s.rowHeightSpin->setRange(10.0, 500.0);
    s.rowHeightSpin->setDecimals(1);
    s.rowHeightSpin->setSuffix(" pt");
    sizes->addWidget(s.rowHeightSpin, 0, 1);
    sizes->addWidget(fieldLabel("列宽", s.cellGroup), 1, 0);
    s.colWidthSpin = new QDoubleSpinBox(s.cellGroup);
    s.colWidthSpin->setObjectName("colWidthSpin");
    s.colWidthSpin->setRange(10.0, 1000.0);
    s.colWidthSpin->setDecimals(1);
    s.colWidthSpin->setSuffix(" pt");
    sizes->addWidget(s.colWidthSpin, 1, 1);
    cellLayout->addLayout(sizes);

    auto* mergeRow = new QHBoxLayout;
    s.mergeButton = new QPushButton("合并单元格", s.cellGroup);
    s.mergeButton->setObjectName("mergeButton");
    s.unmergeButton = new QPushButton("取消合并", s.cellGroup);
    s.unmergeButton->setObjectName("unmergeButton");
    mergeRow->addWidget(s.mergeButton);
    mergeRow->addWidget(s.unmergeButton);
    cellLayout->addLayout(mergeRow);
    layout->addWidget(s.cellGroup);

    // --- the whole object ---
    s.objectGroup = new QWidget(content);
    auto* objectLayout = new QVBoxLayout(s.objectGroup);
    objectLayout->setContentsMargins(0, 0, 0, 0);
    objectLayout->setSpacing(6);
    objectLayout->addWidget(sectionHeading("排列", s.objectGroup));
    auto* objectGrid = new QGridLayout;
    objectGrid->setHorizontalSpacing(8);
    objectGrid->setVerticalSpacing(5);
    int row = 0;
    const auto addObjectRow = [view, objectGrid, &row](const QString& label1, QDoubleSpinBox* box1, const QString& label2,
                                 QWidget* box2, bool right) {
        objectGrid->addWidget(fieldLabel(label1, st(view).objectGroup), row, 0);
        objectGrid->addWidget(box1, row, 1);
        if (box2 != nullptr) {
            objectGrid->addWidget(fieldLabel(label2, st(view).objectGroup), row, 2);
            objectGrid->addWidget(box2, row, 3, right ? Qt::AlignRight : Qt::AlignLeft);
        }
        row++;
    };
    s.xSpin = new QDoubleSpinBox(s.objectGroup);
    s.xSpin->setObjectName("xSpin");
    s.xSpin->setRange(-100000.0, 100000.0);
    s.xSpin->setDecimals(1);
    s.ySpin = new QDoubleSpinBox(s.objectGroup);
    s.ySpin->setObjectName("ySpin");
    s.ySpin->setRange(-100000.0, 100000.0);
    s.ySpin->setDecimals(1);
    addObjectRow("位置 X", s.xSpin, "位置 Y", s.ySpin, false);
    s.widthSpin = new QDoubleSpinBox(s.objectGroup);
    s.widthSpin->setObjectName("widthSpin");
    s.widthSpin->setRange(1.0, 100000.0);
    s.widthSpin->setDecimals(1);
    s.heightSpin = new QDoubleSpinBox(s.objectGroup);
    s.heightSpin->setObjectName("heightSpin");
    s.heightSpin->setRange(1.0, 100000.0);
    s.heightSpin->setDecimals(1);
    addObjectRow("宽", s.widthSpin, "高", s.heightSpin, false);
    s.rotationSpin = new QDoubleSpinBox(s.objectGroup);
    s.rotationSpin->setObjectName("rotationSpin");
    s.rotationSpin->setRange(-360.0, 360.0);
    s.rotationSpin->setDecimals(1);
    s.rotationSpin->setSuffix(" °");
    s.lockSwitch = new SwitchButton(s.objectGroup);
    s.lockSwitch->setObjectName("lockSwitch");
    addObjectRow("旋转", s.rotationSpin, "锁定", s.lockSwitch, true);
    s.visibleSwitch = new SwitchButton(s.objectGroup);
    s.visibleSwitch->setObjectName("visibleSwitch");
    objectGrid->addWidget(fieldLabel("显示", s.objectGroup), row, 0);
    objectGrid->addWidget(s.visibleSwitch, row, 1, Qt::AlignRight);
    objectLayout->addLayout(objectGrid);

    auto* orderRow = new QHBoxLayout;
    orderRow->addWidget(fieldLabel("层级", s.objectGroup));
    const auto orderButton = [view, &orderRow](const char* name, const QString& text) {
        auto* button = miniButton(text, st(view).objectGroup);
        button->setObjectName(name);
        orderRow->addWidget(button);
        return button;
    };
    auto* front = orderButton("bringToFrontButton", "置顶");
    auto* forward = orderButton("bringForwardButton", "上移一层");
    auto* backward = orderButton("sendBackwardButton", "下移一层");
    auto* back = orderButton("sendToBackButton", "置底");
    orderRow->addStretch(1);
    objectLayout->addLayout(orderRow);
    layout->addWidget(s.objectGroup);
    layout->addStretch(1);

    s.arrangePage = makeScroller(content);

    QObject::connect(s.rowHeightSpin, &QDoubleSpinBox::editingFinished, view, [view] { applyRowHeights(view); });
    QObject::connect(s.colWidthSpin, &QDoubleSpinBox::editingFinished, view, [view] { applyColumnWidths(view); });
    QObject::connect(s.mergeButton, &QPushButton::clicked, view, [view] { applyMerge(view, true); });
    QObject::connect(s.unmergeButton, &QPushButton::clicked, view, [view] { applyMerge(view, false); });
    const auto applyBounds = [view] { applyObjectBounds(view); };
    QObject::connect(s.xSpin, &QDoubleSpinBox::editingFinished, view, applyBounds);
    QObject::connect(s.ySpin, &QDoubleSpinBox::editingFinished, view, applyBounds);
    QObject::connect(s.widthSpin, &QDoubleSpinBox::editingFinished, view, applyBounds);
    QObject::connect(s.heightSpin, &QDoubleSpinBox::editingFinished, view, applyBounds);
    QObject::connect(s.rotationSpin, &QDoubleSpinBox::editingFinished, view, [view] { applyRotation(view); });
    QObject::connect(s.lockSwitch, &SwitchButton::toggled, view, [view](bool locked) {
        if (!st(view).loading) {
            applyCommand(view, std::make_unique<app::SetObjectsLockedCommand>(arrangeTargetIds(view), locked));
        }
    });
    QObject::connect(s.visibleSwitch, &SwitchButton::toggled, view, [view](bool visible) {
        if (!st(view).loading) {
            applyCommand(view, std::make_unique<app::SetObjectsVisibleCommand>(arrangeTargetIds(view), visible));
        }
    });
    QObject::connect(front, &QToolButton::clicked, view, [view] { applyOrderChange(view, OrderChange::Front); });
    QObject::connect(forward, &QToolButton::clicked, view, [view] { applyOrderChange(view, OrderChange::Forward); });
    QObject::connect(backward, &QToolButton::clicked, view, [view] { applyOrderChange(view, OrderChange::Backward); });
    QObject::connect(back, &QToolButton::clicked, view, [view] { applyOrderChange(view, OrderChange::Back); });
}

static std::vector<core::EntityId> arrangeTargetIds(InspectorView* view)
{
    InspectorState& s = st(view);
    if (s.selection.cells.has_value()) {
        return {};
    }
    if (!s.selection.objects.empty()) {
        return s.selection.objects;
    }
    if (const core::Table* table = selectedTable(ses(view).model(), s.selection)) {
        return {table->id()};
    }
    return {};
}

static void applyRowHeights(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    if (table == nullptr || !s.selection.cells.has_value() || s.loading || s.executing) {
        return;
    }
    const CellRange range = s.selection.cells->normalized();
    std::vector<std::pair<int, double>> heights;
    for (int row = range.row1; row <= range.row2; ++row) {
        heights.emplace_back(row, s.rowHeightSpin->value());
    }
    applyCommand(view, std::make_unique<app::ResizeRowsCommand>(table->id(), std::move(heights)));
}

static void applyColumnWidths(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    if (table == nullptr || !s.selection.cells.has_value() || s.loading || s.executing) {
        return;
    }
    const CellRange range = s.selection.cells->normalized();
    std::vector<std::pair<int, double>> widths;
    for (int col = range.col1; col <= range.col2; ++col) {
        widths.emplace_back(col, s.colWidthSpin->value());
    }
    applyCommand(view, std::make_unique<app::ResizeColumnsCommand>(table->id(), std::move(widths)));
}

static void applyMerge(InspectorView* view, bool merge)
{
    InspectorState& s = st(view);
    const core::Table* table = selectedTable(ses(view).model(), s.selection);
    if (table == nullptr || !s.selection.cells.has_value()) {
        return;
    }
    const CellRange range = s.selection.cells->normalized();
    if (merge) {
        if (range.isSingleCell()) {
            return;
        }
        applyCommand(view, std::make_unique<app::MergeCellsCommand>(table->id(), range.row1, range.col1, range.row2, range.col2));
        return;
    }
    std::vector<core::EntityId> ids;
    for (const core::MergedRange& merged : table->mergedRanges) {
        const int r1 = table->rowPos(merged.startRowId);
        const int r2 = table->rowPos(merged.endRowId);
        const int c1 = table->colPos(merged.startColId);
        const int c2 = table->colPos(merged.endColId);
        const bool touches = r2 >= range.row1 && r1 <= range.row2 && c2 >= range.col1 && c1 <= range.col2;
        if (r1 >= 0 && c1 >= 0 && touches) {
            ids.push_back(merged.id);
        }
    }
    if (!ids.empty()) {
        applyCommand(view, std::make_unique<app::UnmergeCellsCommand>(table->id(), std::move(ids)));
    }
}

static void applyObjectBounds(InspectorView* view)
{
    InspectorState& s = st(view);
    const std::vector<core::EntityId> ids = arrangeTargetIds(view);
    if (ids.empty() || s.loading || s.executing) {
        return;
    }
    const core::Rect rect{s.xSpin->value(), s.ySpin->value(), s.widthSpin->value(), s.heightSpin->value()};
    std::vector<std::pair<core::EntityId, core::Rect>> bounds;
    for (const core::EntityId id : ids) {
        bounds.emplace_back(id, rect);
    }
    applyCommand(view, std::make_unique<app::SetObjectBoundsCommand>(std::move(bounds)));
}

static void applyRotation(InspectorView* view)
{
    InspectorState& s = st(view);
    const std::vector<core::EntityId> ids = arrangeTargetIds(view);
    if (ids.empty() || s.loading || s.executing) {
        return;
    }
    for (const core::EntityId id : ids) {
        applyCommand(view, std::make_unique<app::RotateObjectCommand>(id, s.rotationSpin->value()));
    }
}

static void applyOrderChange(InspectorView* view, OrderChange change)
{
    const std::vector<core::EntityId> ids = arrangeTargetIds(view);
    if (ids.size() != 1) {
        return;
    }
    const core::DocumentModel& model = ses(view).model();
    const core::Sheet* sheet = model.sheetOfObject(ids.front());
    if (sheet == nullptr) {
        return;
    }
    // The sheet's objects bottom to top, with the target moved.
    std::vector<core::EntityId> order;
    order.reserve(sheet->objects.size());
    for (const auto& object : sheet->objects) {
        order.push_back(object->id());
    }
    const auto position = std::find(order.begin(), order.end(), ids.front());
    if (position == order.end()) {
        return;
    }
    const auto index = static_cast<int>(position - order.begin());
    const int last = static_cast<int>(order.size()) - 1;
    switch (change) {
    case OrderChange::Front:
        std::rotate(position, position + 1, order.end());
        break;
    case OrderChange::Back:
        std::rotate(order.begin(), position, position + 1);
        break;
    case OrderChange::Forward:
        if (index < last) {
            std::swap(order[static_cast<std::size_t>(index)], order[static_cast<std::size_t>(index + 1)]);
        }
        break;
    case OrderChange::Backward:
        if (index > 0) {
            std::swap(order[static_cast<std::size_t>(index)], order[static_cast<std::size_t>(index - 1)]);
        }
        break;
    }
    applyCommand(view, std::make_unique<app::SetObjectOrderCommand>(sheet->id, std::move(order)));
}

static void refreshArrangePage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::DocumentModel& model = ses(view).model();
    const core::Table* table = selectedTable(model, s.selection);
    const bool hasCells = table != nullptr && s.selection.cells.has_value();
    const std::vector<core::EntityId> ids = arrangeTargetIds(view);
    const core::CanvasObject* object = ids.size() == 1 ? model.objectById(ids.front()) : nullptr;
    s.cellGroup->setVisible(hasCells);
    s.objectGroup->setVisible(object != nullptr);
    s.arrangePage->setEnabled(hasCells || object != nullptr);
    if (hasCells) {
        const CellRange range = s.selection.cells->normalized();
        const int row = std::clamp(range.row1, 0, table->rowCount() - 1);
        const int col = std::clamp(range.col1, 0, table->colCount() - 1);
        s.rowHeightSpin->setValue(table->rows[static_cast<std::size_t>(row)].height);
        s.colWidthSpin->setValue(table->cols[static_cast<std::size_t>(col)].width);
    }
    if (object != nullptr) {
        s.xSpin->setValue(object->x());
        s.ySpin->setValue(object->y());
        s.widthSpin->setValue(object->width());
        s.heightSpin->setValue(object->height());
        s.rotationSpin->setValue(object->rotation());
        s.lockSwitch->setChecked(object->isLocked());
        s.visibleSwitch->setChecked(object->isVisible());
    }
}

// ---------------------------------------------------------------------------------------------
// pages: 图表 and 系列数据
// ---------------------------------------------------------------------------------------------

static void buildChartPage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    layout->addWidget(sectionHeading("图表", content));
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(5);
    int row = 0;
    grid->addWidget(fieldLabel("类型", content), row, 0);
    s.chartTypeCombo = new QComboBox(content);
    s.chartTypeCombo->setObjectName("chartTypeCombo");
    const std::pair<const char*, const char*> types[] = {
        {core::Chart::kColumn.data(), "柱状图"}, {core::Chart::kStackedColumn.data(), "堆叠柱状图"},
        {core::Chart::kBar.data(), "条形图"}, {core::Chart::kLine.data(), "折线图"},
        {core::Chart::kArea.data(), "面积图"}, {core::Chart::kPie.data(), "饼图"},
        {core::Chart::kDonut.data(), "环形图"}, {core::Chart::kScatter.data(), "散点图"},
    };
    for (const auto& [type, label] : types) {
        s.chartTypeCombo->addItem(QString::fromUtf8(label), QString::fromUtf8(type));
    }
    grid->addWidget(s.chartTypeCombo, row++, 1);
    grid->addWidget(fieldLabel("标题", content), row, 0);
    s.chartTitleEdit = new QLineEdit(content);
    s.chartTitleEdit->setObjectName("chartTitleEdit");
    grid->addWidget(s.chartTitleEdit, row++, 1);
    layout->addLayout(grid);

    auto* switches = new QGridLayout;
    switches->setHorizontalSpacing(8);
    switches->setVerticalSpacing(6);
    int switchRow = 0;
    const auto chartSwitch = [content, &switches, &switchRow](const QString& label, const char* name) {
        switches->addWidget(fieldLabel(label, content), switchRow, 0);
        auto* toggle = new SwitchButton(content);
        toggle->setObjectName(name);
        switches->addWidget(toggle, switchRow, 1, Qt::AlignRight);
        switchRow++;
        return toggle;
    };
    s.chartLegendSwitch = chartSwitch("图例", "chartLegendSwitch");
    s.chartDataLabelSwitch = chartSwitch("数据标签", "chartDataLabelsSwitch");
    s.chartGridSwitch = chartSwitch("网格线", "chartGridSwitch");
    layout->addLayout(switches);
    layout->addStretch(1);

    s.chartPage = makeScroller(content);

    const auto applyChart = [view] { applyChartChange(view); };
    QObject::connect(s.chartTypeCombo, &QComboBox::currentIndexChanged, view, applyChart);
    QObject::connect(s.chartTitleEdit, &QLineEdit::editingFinished, view, applyChart);
    QObject::connect(s.chartLegendSwitch, &SwitchButton::toggled, view, applyChart);
    QObject::connect(s.chartDataLabelSwitch, &SwitchButton::toggled, view, applyChart);
    QObject::connect(s.chartGridSwitch, &SwitchButton::toggled, view, applyChart);
}

static void applyChartChange(InspectorView* view)
{
    InspectorState& s = st(view);
    if (s.loading || s.executing) {
        return;
    }
    const core::Chart* chart = selectedObjectOfType<core::Chart>(ses(view).model(), s.selection);
    if (chart == nullptr) {
        return;
    }
    auto replacement = chart->clone();
    auto* changed = static_cast<core::Chart*>(replacement.get());
    changed->chartType = s.chartTypeCombo->currentData().toString().toStdString();
    changed->title = s.chartTitleEdit->text().toStdString();
    core::Json config = core::Json::parse(chart->configJson).value_or(core::Json::object());
    config.set("showLegend", s.chartLegendSwitch->isChecked());
    config.set("showDataLabels", s.chartDataLabelSwitch->isChecked());
    config.set("showGrid", s.chartGridSwitch->isChecked());
    changed->configJson = config.dump();
    applyCommand(view, std::make_unique<app::ReplaceObjectCommand>(std::move(replacement)));
}

static void refreshChartPage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Chart* chart = selectedObjectOfType<core::Chart>(ses(view).model(), s.selection);
    s.chartPage->setEnabled(chart != nullptr);
    if (chart != nullptr) {
        const int index = s.chartTypeCombo->findData(QString::fromStdString(chart->chartType));
        s.chartTypeCombo->setCurrentIndex(index >= 0 ? index : 0);
        s.chartTitleEdit->setText(QString::fromStdString(chart->title));
        const core::Json config = core::Json::parse(chart->configJson).value_or(core::Json::object());
        s.chartLegendSwitch->setChecked(config["showLegend"].toBool(true));
        s.chartDataLabelSwitch->setChecked(config["showDataLabels"].toBool(false));
        s.chartGridSwitch->setChecked(config["showGrid"].toBool(true));
    }
}

static void buildSeriesPage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    layout->addWidget(sectionHeading("系列数据", content));
    s.seriesSourceLabel = new QLabel(content);
    s.seriesSourceLabel->setObjectName("seriesSourceLabel");
    s.seriesSourceLabel->setFont(theme().sans(theme().chromeFontSize + 0.5));
    s.seriesSourceLabel->setStyleSheet("color: #3D4657;");
    s.seriesSourceLabel->setWordWrap(true);
    layout->addWidget(s.seriesSourceLabel);

    auto* switches = new QGridLayout;
    switches->addWidget(fieldLabel("首行为系列名称", content), 0, 0);
    s.seriesNamesSwitch = new SwitchButton(content);
    s.seriesNamesSwitch->setObjectName("seriesNamesSwitch");
    switches->addWidget(s.seriesNamesSwitch, 0, 1, Qt::AlignRight);
    switches->addWidget(fieldLabel("首列为分类", content), 1, 0);
    s.seriesCategoriesSwitch = new SwitchButton(content);
    s.seriesCategoriesSwitch->setObjectName("seriesCategoriesSwitch");
    switches->addWidget(s.seriesCategoriesSwitch, 1, 1, Qt::AlignRight);
    layout->addLayout(switches);

    auto* note = new QLabel("在画布上框选表格区域即可调整图表的数据范围。", content);
    note->setFont(theme().sans(theme().chromeFontSize));
    note->setStyleSheet("color: #6B7280;");
    note->setWordWrap(true);
    layout->addWidget(note);
    layout->addStretch(1);

    s.seriesPage = makeScroller(content);

    QObject::connect(s.seriesNamesSwitch, &SwitchButton::toggled, view, [view] { applySeriesChange(view); });
    QObject::connect(s.seriesCategoriesSwitch, &SwitchButton::toggled, view, [view] { applySeriesChange(view); });
}

static void applySeriesChange(InspectorView* view)
{
    InspectorState& s = st(view);
    if (s.loading || s.executing) {
        return;
    }
    const core::Chart* chart = selectedObjectOfType<core::Chart>(ses(view).model(), s.selection);
    if (chart == nullptr) {
        return;
    }
    auto replacement = chart->clone();
    auto* changed = static_cast<core::Chart*>(replacement.get());
    core::ChartSource source = core::chartSource(*changed).value_or(core::ChartSource{});
    source.namesInFirstRow = s.seriesNamesSwitch->isChecked();
    source.categoriesInFirstCol = s.seriesCategoriesSwitch->isChecked();
    core::setChartSource(*changed, source);
    applyCommand(view, std::make_unique<app::ReplaceObjectCommand>(std::move(replacement)));
}

static void refreshSeriesPage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Chart* chart = selectedObjectOfType<core::Chart>(ses(view).model(), s.selection);
    s.seriesPage->setEnabled(chart != nullptr);
    if (chart != nullptr) {
        const std::optional<core::ChartSource> source = core::chartSource(*chart);
        const core::Table* table = source.has_value() ? ses(view).model().tableById(source->tableId) : nullptr;
        s.seriesSourceLabel->setText(table != nullptr ? QString("数据源：%1").arg(QString::fromStdString(table->name()))
                                                      : QString("图表尚未绑定数据"));
        s.seriesNamesSwitch->setEnabled(source.has_value());
        s.seriesCategoriesSwitch->setEnabled(source.has_value());
        s.seriesNamesSwitch->setChecked(source.has_value() && source->namesInFirstRow);
        s.seriesCategoriesSwitch->setChecked(source.has_value() && source->categoriesInFirstCol);
    }
}

// ---------------------------------------------------------------------------------------------
// pages: 样式 (shape) and 图片
// ---------------------------------------------------------------------------------------------

static void buildShapePage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    layout->addWidget(sectionHeading("样式", content));
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(6);
    grid->setColumnStretch(1, 1);
    int row = 0;
    const auto shapeRow = [content, &grid, &row](const QString& label, QWidget* control) {
        grid->addWidget(fieldLabel(label, content), row, 0);
        if (control->metaObject()->inherits(&ColorPickButton::staticMetaObject)) {
            grid->addWidget(control, row, 1, Qt::AlignRight);
        } else {
            grid->addWidget(control, row, 1);
        }
        row++;
    };
    s.shapeKindCombo = new QComboBox(content);
    s.shapeKindCombo->setObjectName("shapeKindCombo");
    const std::pair<const char*, const char*> kinds[] = {
        {"rect", "矩形"}, {"rounded_rect", "圆角矩形"}, {"ellipse", "椭圆"}, {"triangle", "三角形"},
        {"diamond", "菱形"}, {"arrow", "箭头"}, {"line", "线条"}, {"star", "星形"},
    };
    for (const auto& [kind, label] : kinds) {
        s.shapeKindCombo->addItem(QString::fromUtf8(label), QString::fromUtf8(kind));
    }
    shapeRow("形状", s.shapeKindCombo);
    s.shapeFillButton = new ColorPickButton(content);
    s.shapeFillButton->setObjectName("shapeFillButton");
    shapeRow("填充颜色", s.shapeFillButton);
    s.shapeStrokeButton = new ColorPickButton(content);
    s.shapeStrokeButton->setObjectName("shapeStrokeButton");
    shapeRow("描边颜色", s.shapeStrokeButton);
    s.shapeWidthSpin = new QDoubleSpinBox(content);
    s.shapeWidthSpin->setObjectName("shapeStrokeWidthSpin");
    s.shapeWidthSpin->setRange(0.0, 50.0);
    s.shapeWidthSpin->setDecimals(1);
    shapeRow("线宽", s.shapeWidthSpin);
    s.shapeRadiusSpin = new QDoubleSpinBox(content);
    s.shapeRadiusSpin->setObjectName("shapeCornerRadiusSpin");
    s.shapeRadiusSpin->setRange(0.0, 200.0);
    s.shapeRadiusSpin->setDecimals(1);
    shapeRow("圆角半径", s.shapeRadiusSpin);
    layout->addLayout(grid);

    layout->addWidget(fieldLabel("说明文字", content));
    s.shapeTextEdit = new QPlainTextEdit(content);
    s.shapeTextEdit->setObjectName("shapeCaptionEdit");
    s.shapeTextEdit->setMaximumHeight(72);
    layout->addWidget(s.shapeTextEdit);
    layout->addStretch(1);

    s.shapePage = makeScroller(content);

    const auto applyShape = [view] { applyShapeChange(view); };
    QObject::connect(s.shapeKindCombo, &QComboBox::currentIndexChanged, view, applyShape);
    QObject::connect(s.shapeFillButton, &ColorPickButton::colorPicked, view, applyShape);
    QObject::connect(s.shapeStrokeButton, &ColorPickButton::colorPicked, view, applyShape);
    QObject::connect(s.shapeWidthSpin, &QDoubleSpinBox::valueChanged, view, applyShape);
    QObject::connect(s.shapeRadiusSpin, &QDoubleSpinBox::valueChanged, view, applyShape);
    QObject::connect(s.shapeTextEdit, &QPlainTextEdit::textChanged, view, applyShape);
}

static void applyShapeChange(InspectorView* view)
{
    InspectorState& s = st(view);
    if (s.loading || s.executing) {
        return;
    }
    const core::Shape* shape = selectedObjectOfType<core::Shape>(ses(view).model(), s.selection);
    if (shape == nullptr) {
        return;
    }
    auto replacement = shape->clone();
    auto* changed = static_cast<core::Shape*>(replacement.get());
    changed->shapeKind = s.shapeKindCombo->currentData().toString().toStdString();
    changed->fillColor =
        s.shapeFillButton->color().isValid() ? s.shapeFillButton->color().name(QColor::HexRgb).toStdString() : std::string();
    changed->strokeColor = s.shapeStrokeButton->color().isValid() ? s.shapeStrokeButton->color().name(QColor::HexRgb).toStdString()
                                                                 : std::string();
    changed->strokeWidth = s.shapeWidthSpin->value();
    changed->cornerRadius = s.shapeRadiusSpin->value();
    changed->text = s.shapeTextEdit->toPlainText().toStdString();
    applyCommand(view, std::make_unique<app::ReplaceObjectCommand>(std::move(replacement)));
}

static void refreshShapePage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Shape* shape = selectedObjectOfType<core::Shape>(ses(view).model(), s.selection);
    s.shapePage->setEnabled(shape != nullptr);
    if (shape != nullptr) {
        const int index = s.shapeKindCombo->findData(QString::fromStdString(shape->shapeKind));
        s.shapeKindCombo->setCurrentIndex(index >= 0 ? index : 0);
        s.shapeFillButton->setColor(
            shape->fillColor.empty() ? QColor() : QColor(QString::fromStdString(shape->fillColor)));
        s.shapeStrokeButton->setColor(
            shape->strokeColor.empty() ? QColor() : QColor(QString::fromStdString(shape->strokeColor)));
        s.shapeWidthSpin->setValue(shape->strokeWidth);
        s.shapeRadiusSpin->setValue(shape->cornerRadius);
        const QString caption = QString::fromStdString(shape->text);
        if (s.shapeTextEdit->toPlainText() != caption) {
            s.shapeTextEdit->setPlainText(caption);
        }
    }
}

static void buildImagePage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    layout->addWidget(sectionHeading("图片", content));
    s.imageFormatLabel = new QLabel(content);
    s.imageFormatLabel->setFont(theme().sans(theme().chromeFontSize + 0.5));
    layout->addWidget(s.imageFormatLabel);
    s.imageSizeLabel = new QLabel(content);
    s.imageSizeLabel->setFont(theme().sans(theme().chromeFontSize + 0.5));
    s.imageSizeLabel->setStyleSheet("color: #3D4657;");
    layout->addWidget(s.imageSizeLabel);
    auto* note = new QLabel("大小与位置在 排列 页调整。", content);
    note->setFont(theme().sans(theme().chromeFontSize));
    note->setStyleSheet("color: #6B7280;");
    layout->addWidget(note);
    layout->addStretch(1);

    s.imagePage = makeScroller(content);
}

static void refreshImagePage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::Image* image = selectedObjectOfType<core::Image>(ses(view).model(), s.selection);
    s.imagePage->setEnabled(image != nullptr);
    if (image != nullptr) {
        s.imageFormatLabel->setText(QString("格式：%1").arg(QString::fromStdString(image->mimeType)));
        QString pixels;
        const std::string bytes = ses(view).mediaBytes(image->sha256);
        if (!bytes.empty()) {
            QImage picture;
            if (picture.loadFromData(reinterpret_cast<const uchar*>(bytes.data()), static_cast<int>(bytes.size()))) {
                pixels = QString("%1 × %2 像素").arg(picture.width()).arg(picture.height());
            }
        }
        s.imageSizeLabel->setText(pixels.isEmpty()
                ? QString("大小：%1 × %2").arg(image->width(), 0, 'f', 0).arg(image->height(), 0, 'f', 0)
                : pixels);
    }
}

// ---------------------------------------------------------------------------------------------
// pages: 查询 and 单元格 of a query table
// ---------------------------------------------------------------------------------------------

static void buildQueryPages(InspectorView* view)
{
    InspectorState& s = st(view);
    // 查询: the statement of the selected query table.
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(6);

    layout->addWidget(sectionHeading("查询", content));
    s.querySqlEdit = new QPlainTextEdit(content);
    s.querySqlEdit->setObjectName("querySqlEdit");
    s.querySqlEdit->setFont(theme().monospace(theme().baseFontSize - 0.5));
    s.querySqlEdit->setPlaceholderText("SELECT …");
    layout->addWidget(s.querySqlEdit, 1);
    auto* runRow = new QHBoxLayout;
    runRow->addWidget(fieldLabel("自动刷新", content));
    s.queryAutoRefreshSwitch = new SwitchButton(content);
    s.queryAutoRefreshSwitch->setObjectName("queryAutoRefreshSwitch");
    runRow->addWidget(s.queryAutoRefreshSwitch);
    runRow->addStretch(1);
    s.queryRunButton = new QPushButton("运行", content);
    s.queryRunButton->setObjectName("queryRunButton");
    runRow->addWidget(s.queryRunButton);
    layout->addLayout(runRow);

    s.querySqlPage = makeScroller(content);

    QObject::connect(s.queryRunButton, &QPushButton::clicked, view, [view] { applyQuerySql(view); });
    QObject::connect(s.queryAutoRefreshSwitch, &SwitchButton::toggled, view, [view](bool on) { applyQueryAutoRefresh(view, on); });

    // 单元格: the per-column number format of a query table.
    auto* cellContent = new QWidget(view);
    auto* cellLayout = new QVBoxLayout(cellContent);
    cellLayout->setContentsMargins(2, 2, 2, 8);
    cellLayout->setSpacing(6);
    cellLayout->addWidget(sectionHeading("按列设置格式", cellContent));
    auto* grid = new QGridLayout;
    grid->addWidget(fieldLabel("列", cellContent), 0, 0);
    s.queryColumnCombo = new QComboBox(cellContent);
    s.queryColumnCombo->setObjectName("queryColumnCombo");
    grid->addWidget(s.queryColumnCombo, 0, 1);
    grid->addWidget(fieldLabel("格式", cellContent), 1, 0);
    s.queryFormatCombo = new QComboBox(cellContent);
    s.queryFormatCombo->setObjectName("queryFormatCombo");
    for (int kind = 0; kind <= static_cast<int>(core::FormatKind::Popup); ++kind) {
        const auto formatKind = static_cast<core::FormatKind>(kind);
        s.queryFormatCombo->addItem(QString::fromUtf8(core::formatKindLabel(formatKind)), kind);
    }
    grid->addWidget(s.queryFormatCombo, 1, 1);
    cellLayout->addLayout(grid);
    auto* note = new QLabel("选择列和格式后立即写入查询表的列设置。", cellContent);
    note->setFont(theme().sans(theme().chromeFontSize));
    note->setStyleSheet("color: #6B7280;");
    note->setWordWrap(true);
    cellLayout->addWidget(note);
    cellLayout->addStretch(1);

    s.queryCellPage = makeScroller(cellContent);

    QObject::connect(s.queryColumnCombo, &QComboBox::currentIndexChanged, view, [view](int) {
        InspectorState& state = st(view);
        if (state.loading || state.executing) {
            return;
        }
        state.loading = true;
        refreshQueryPages(view);
        state.loading = false;
    });
    QObject::connect(s.queryFormatCombo, &QComboBox::currentIndexChanged, view, [view] { applyQueryColumnFormat(view); });
}

static void applyQuerySql(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::QueryTable* query = selectedObjectOfType<core::QueryTable>(ses(view).model(), s.selection);
    if (query == nullptr || s.executing) {
        return;
    }
    auto replacement = query->clone();
    static_cast<core::QueryTable*>(replacement.get())->sqlText = s.querySqlEdit->toPlainText().toStdString();
    const core::EntityId id = replacement->id();
    if (applyCommand(view, std::make_unique<app::ReplaceObjectCommand>(std::move(replacement)))) {
        ses(view).refreshQueryTable(id);
    }
}

static void applyQueryAutoRefresh(InspectorView* view, bool on)
{
    InspectorState& s = st(view);
    if (s.loading || s.executing) {
        return;
    }
    const core::QueryTable* query = selectedObjectOfType<core::QueryTable>(ses(view).model(), s.selection);
    if (query == nullptr) {
        return;
    }
    auto replacement = query->clone();
    static_cast<core::QueryTable*>(replacement.get())->autoRefresh = on;
    applyCommand(view, std::make_unique<app::ReplaceObjectCommand>(std::move(replacement)));
}

static void applyQueryColumnFormat(InspectorView* view)
{
    InspectorState& s = st(view);
    if (s.loading || s.executing) {
        return;
    }
    const core::QueryTable* query = selectedObjectOfType<core::QueryTable>(ses(view).model(), s.selection);
    if (query == nullptr || s.queryColumnCombo->count() == 0) {
        return;
    }
    const int colPos = s.queryColumnCombo->currentIndex();
    if (colPos < 0 || colPos >= query->colCount()) {
        return;
    }
    auto replacement = query->clone();
    auto* changed = static_cast<core::QueryTable*>(replacement.get());
    const auto kind = static_cast<core::FormatKind>(s.queryFormatCombo->currentData().toInt());
    if (kind == core::FormatKind::Auto) {
        changed->setColumnFormat(colPos, core::Json());
    } else {
        changed->setColumnFormat(colPos, core::cellFormatToJson(core::CellFormat::defaultsFor(kind)));
    }
    changed->refreshColumnCache(ses(view).model().formats());
    applyCommand(view, std::make_unique<app::ReplaceObjectCommand>(std::move(replacement)));
}

static void refreshQueryPages(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::QueryTable* query = selectedObjectOfType<core::QueryTable>(ses(view).model(), s.selection);
    s.querySqlPage->setEnabled(query != nullptr);
    s.queryCellPage->setEnabled(query != nullptr);
    if (query != nullptr) {
        if (s.querySqlEdit->toPlainText().toStdString() != query->sqlText) {
            s.querySqlEdit->setPlainText(QString::fromStdString(query->sqlText));
        }
        s.queryAutoRefreshSwitch->setChecked(query->autoRefresh);
        QStringList columns;
        for (const std::string& column : query->result.columns) {
            columns << QString::fromStdString(column);
        }
        QStringList current;
        for (int i = 0; i < s.queryColumnCombo->count(); ++i) {
            current << s.queryColumnCombo->itemText(i);
        }
        if (columns != current) {
            s.queryColumnCombo->clear();
            s.queryColumnCombo->addItems(columns);
        }
        // The format of the chosen column.
        const int colPos = s.queryColumnCombo->currentIndex();
        const core::Json format = query->columnFormat(colPos);
        if (format.isObject()) {
            const auto kind = core::cellFormatFromJson(format).kind;
            const int index = s.queryFormatCombo->findData(static_cast<int>(kind));
            s.queryFormatCombo->setCurrentIndex(index >= 0 ? index : 0);
        } else {
            s.queryFormatCombo->setCurrentIndex(0);
        }
    } else {
        s.querySqlEdit->clear();
        s.queryColumnCombo->clear();
    }
}

// ---------------------------------------------------------------------------------------------
// tab: 整理 (sort, filter, conditional highlighting, categories)
// ---------------------------------------------------------------------------------------------

static void buildOrganizeTab(InspectorView* view)
{
    InspectorState& s = st(view);
    s.organizeTab = new QWidget(view);
    auto* outerLayout = new QVBoxLayout(s.organizeTab);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSpacing(0);

    auto* scrollContent = new QWidget(s.organizeTab);
    auto* layout = new QVBoxLayout(scrollContent);
    layout->setContentsMargins(10, 10, 10, 12);
    layout->setSpacing(8);

    s.organizeHintLabel = new QLabel("选中一个表格，即可在这里排序、筛选其中的数据。", scrollContent);
    s.organizeHintLabel->setObjectName("organizeHintLabel");
    s.organizeHintLabel->setFont(theme().sans(theme().chromeFontSize + 0.5));
    s.organizeHintLabel->setStyleSheet("color: #6B7280; padding: 12px 4px;");
    s.organizeHintLabel->setWordWrap(true);
    layout->addWidget(s.organizeHintLabel);

    s.organizeBody = new QWidget(scrollContent);
    auto* body = new QVBoxLayout(s.organizeBody);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(8);

    // --- 排序 ---
    body->addWidget(sectionHeading("排序", s.organizeBody));
    s.sortLevelsList = new QListWidget(s.organizeBody);
    s.sortLevelsList->setObjectName("sortLevelsList");
    s.sortLevelsList->setFont(theme().sans(theme().chromeFontSize + 0.5));
    s.sortLevelsList->setMinimumHeight(56);
    s.sortLevelsList->setMaximumHeight(92);
    body->addWidget(s.sortLevelsList);

    auto* sortEditor = new QHBoxLayout;
    sortEditor->setSpacing(6);
    sortEditor->addWidget(fieldLabel("依据", s.organizeBody));
    s.sortColumnCombo = new QComboBox(s.organizeBody);
    s.sortColumnCombo->setObjectName("sortColumnCombo");
    s.sortColumnCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    s.sortColumnCombo->setMinimumContentsLength(5);
    sortEditor->addWidget(s.sortColumnCombo, 1);
    s.sortOrderCombo = new QComboBox(s.organizeBody);
    s.sortOrderCombo->setObjectName("sortOrderCombo");
    s.sortOrderCombo->addItem("升序");
    s.sortOrderCombo->addItem("降序");
    sortEditor->addWidget(s.sortOrderCombo);
    body->addLayout(sortEditor);

    auto* sortButtons = new QHBoxLayout;
    sortButtons->setSpacing(4);
    const auto sortMini = [view, &sortButtons](const char* name, const QString& text) {
        auto* button = miniButton(text, st(view).organizeBody);
        button->setObjectName(name);
        sortButtons->addWidget(button);
        return button;
    };
    QObject::connect(sortMini("sortAddButton", "添加"), &QToolButton::clicked, view, [view] { addSortLevel(view); });
    QObject::connect(sortMini("sortDeleteButton", "删除"), &QToolButton::clicked, view, [view] { deleteSortLevel(view); });
    QObject::connect(sortMini("sortUpButton", "上移"), &QToolButton::clicked, view, [view] { moveSortLevel(view, -1); });
    QObject::connect(sortMini("sortDownButton", "下移"), &QToolButton::clicked, view, [view] { moveSortLevel(view, 1); });
    sortButtons->addStretch(1);
    s.sortApplyButton = new QPushButton("排序", s.organizeBody);
    s.sortApplyButton->setObjectName("sortApplyButton");
    sortButtons->addWidget(s.sortApplyButton);
    body->addLayout(sortButtons);

    auto* sep1 = new QFrame(s.organizeBody);
    sep1->setFrameShape(QFrame::HLine);
    sep1->setStyleSheet("background: #E6E9EF; max-height: 1px; border: none;");
    body->addWidget(sep1);

    // --- 筛选 ---
    body->addWidget(sectionHeading("筛选", s.organizeBody));
    s.filterRulesList = new QListWidget(s.organizeBody);
    s.filterRulesList->setObjectName("filterRulesList");
    s.filterRulesList->setFont(theme().sans(theme().chromeFontSize + 0.5));
    s.filterRulesList->setMinimumHeight(56);
    s.filterRulesList->setMaximumHeight(96);
    body->addWidget(s.filterRulesList);

    auto* filterEditor = new QHBoxLayout;
    filterEditor->setSpacing(6);
    filterEditor->addWidget(fieldLabel("列", s.organizeBody));
    s.filterColumnCombo = new QComboBox(s.organizeBody);
    s.filterColumnCombo->setObjectName("filterColumnCombo");
    s.filterColumnCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    s.filterColumnCombo->setMinimumContentsLength(5);
    filterEditor->addWidget(s.filterColumnCombo, 1);
    s.filterOpCombo = new QComboBox(s.organizeBody);
    s.filterOpCombo->setObjectName("filterOpCombo");
    for (const char* op : {"等于", "不等于", "大于", "小于", "包含", "为空"}) {
        s.filterOpCombo->addItem(op);
    }
    filterEditor->addWidget(s.filterOpCombo);
    body->addLayout(filterEditor);

    auto* filterValueRow = new QHBoxLayout;
    filterValueRow->setSpacing(6);
    filterValueRow->addWidget(fieldLabel("值", s.organizeBody));
    s.filterValueEdit = new QLineEdit(s.organizeBody);
    s.filterValueEdit->setObjectName("filterValueEdit");
    s.filterValueEdit->setPlaceholderText("匹配值");
    filterValueRow->addWidget(s.filterValueEdit, 1);
    body->addLayout(filterValueRow);

    auto* filterOptionsRow = new QHBoxLayout;
    filterOptionsRow->setSpacing(6);
    filterOptionsRow->addWidget(fieldLabel("满足", s.organizeBody));
    s.filterLogicCombo = new QComboBox(s.organizeBody);
    s.filterLogicCombo->setObjectName("filterLogicCombo");
    s.filterLogicCombo->addItem("所有规则");
    s.filterLogicCombo->addItem("任一规则");
    filterOptionsRow->addWidget(s.filterLogicCombo, 1);
    filterOptionsRow->addSpacing(6);
    filterOptionsRow->addWidget(fieldLabel("启用", s.organizeBody));
    s.filterEnabledSwitch = new SwitchButton(s.organizeBody);
    s.filterEnabledSwitch->setObjectName("filterRuleEnabledSwitch");
    s.filterEnabledSwitch->setChecked(true);
    filterOptionsRow->addWidget(s.filterEnabledSwitch);
    body->addLayout(filterOptionsRow);

    auto* filterButtons = new QHBoxLayout;
    filterButtons->setSpacing(4);
    const auto filterMini = [view, &filterButtons](const char* name, const QString& text) {
        auto* button = miniButton(text, st(view).organizeBody);
        button->setObjectName(name);
        filterButtons->addWidget(button);
        return button;
    };
    QObject::connect(filterMini("filterAddButton", "添加"), &QToolButton::clicked, view, [view] { addFilterRule(view); });
    QObject::connect(filterMini("filterDeleteButton", "删除"), &QToolButton::clicked, view, [view] { deleteFilterRule(view); });
    filterButtons->addStretch(1);
    s.filterApplyButton = new QPushButton("应用筛选", s.organizeBody);
    s.filterApplyButton->setObjectName("filterApplyButton");
    filterButtons->addWidget(s.filterApplyButton);
    s.filterClearButton = new QPushButton("清除", s.organizeBody);
    s.filterClearButton->setObjectName("filterClearButton");
    filterButtons->addWidget(s.filterClearButton);
    body->addLayout(filterButtons);

    auto* sep2 = new QFrame(s.organizeBody);
    sep2->setFrameShape(QFrame::HLine);
    sep2->setStyleSheet("background: #E6E9EF; max-height: 1px; border: none;");
    body->addWidget(sep2);

    // --- 条件高亮 (the shared editor) ---
    s.organizeConditionalEditor = new ConditionalRulesEditor(ses(view), s.organizeBody);
    body->addWidget(s.organizeConditionalEditor);

    auto* sep3 = new QFrame(s.organizeBody);
    sep3->setFrameShape(QFrame::HLine);
    sep3->setStyleSheet("background: #E6E9EF; max-height: 1px; border: none;");
    body->addWidget(sep3);

    // --- 分类分组 ---
    body->addWidget(sectionHeading("分类分组", s.organizeBody));
    auto* categories = new QLabel("即将推出", s.organizeBody);
    categories->setFont(theme().sans(theme().chromeFontSize));
    categories->setStyleSheet("color: #6B7280;");
    body->addWidget(categories);
    body->addStretch(1);

    layout->addWidget(s.organizeBody, 1);
    outerLayout->addWidget(makeScroller(scrollContent));

    s.mainTabs->addTab(s.organizeTab, "整理");

    QObject::connect(s.sortApplyButton, &QPushButton::clicked, view, [view] { applySort(view); });
    QObject::connect(s.filterApplyButton, &QPushButton::clicked, view, [view] { applyFilter(view); });
    QObject::connect(s.filterClearButton, &QPushButton::clicked, view, [view] { clearFilter(view); });
}

// The table the organize tab works on: the table with the focus, or the one
// selected object that is a table.
static core::EntityId organizeTableId(InspectorView* view)
{
    InspectorState& s = st(view);
    if (const core::Table* table = selectedTable(ses(view).model(), s.selection)) {
        return table->id();
    }
    if (s.selection.objects.size() == 1 && ses(view).model().tableById(s.selection.objects.front()) != nullptr) {
        return s.selection.objects.front();
    }
    return core::kInvalidId;
}

static void fillColumnCombo(InspectorView* view, QComboBox& combo, const core::Table& table)
{
    InspectorState& s = st(view);
    const QString previous = combo.currentText();
    combo.clear();
    for (int col = 0; col < table.colCount(); ++col) {
        QString title = QString::fromStdString(table.columnTitle(col));
        if (title.isEmpty()) {
            title = QString("列 %1").arg(QString::fromStdString(core::columnLabel(col)));
        }
        combo.addItem(title, col);
    }
    const int index = combo.findText(previous);
    combo.setCurrentIndex(index >= 0 ? index : 0);
    (void)s;
}

static QString sortLevelText(InspectorView* view, int colPos, bool ascending)
{
    InspectorState& s = st(view);
    const int column = std::clamp(colPos, 0, std::max(0, s.sortColumnCombo->count() - 1));
    const QString title = s.sortColumnCombo->itemText(column);
    return QString("%1 %2").arg(title.isEmpty() ? "列" : title, ascending ? "升序" : "降序");
}

static void addSortLevel(InspectorView* view)
{
    InspectorState& s = st(view);
    if (organizeTableId(view) == core::kInvalidId) {
        return;
    }
    auto* item = new QListWidgetItem(sortLevelText(view, s.sortColumnCombo->currentIndex(), s.sortOrderCombo->currentIndex() == 0),
        s.sortLevelsList);
    item->setData(Qt::UserRole, s.sortColumnCombo->currentIndex());
    item->setData(Qt::UserRole + 1, s.sortOrderCombo->currentIndex() == 0);
    s.sortLevelsList->setCurrentItem(item);
}

static void deleteSortLevel(InspectorView* view)
{
    InspectorState& s = st(view);
    const QList<QListWidgetItem*> selected = s.sortLevelsList->selectedItems();
    for (QListWidgetItem* item : selected) {
        delete s.sortLevelsList->takeItem(s.sortLevelsList->row(item));
    }
}

static void moveSortLevel(InspectorView* view, int direction)
{
    InspectorState& s = st(view);
    const int row = s.sortLevelsList->currentRow();
    const int target = row + direction;
    if (row < 0 || target < 0 || target >= s.sortLevelsList->count()) {
        return;
    }
    QListWidgetItem* item = s.sortLevelsList->takeItem(row);
    s.sortLevelsList->insertItem(target, item);
    s.sortLevelsList->setCurrentItem(item);
}

static void applySort(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::EntityId tableId = organizeTableId(view);
    const core::Table* table = ses(view).model().tableById(tableId);
    if (table == nullptr || s.sortLevelsList->count() == 0) {
        return;
    }
    // The levels in list order.
    struct Level {
        int colPos;
        bool ascending;
    };
    std::vector<Level> sortLevels;
    for (int i = 0; i < s.sortLevelsList->count(); ++i) {
        QListWidgetItem* item = s.sortLevelsList->item(i);
        sortLevels.push_back(Level{std::clamp(item->data(Qt::UserRole).toInt(), 0, table->colCount() - 1),
            item->data(Qt::UserRole + 1).toBool()});
    }

    // One row order for the inspector and the header menu (app::sortedRowOrder):
    // header rows on top, footer rows at the bottom, the body sorted by the levels.
    std::vector<app::SortLevel> levels;
    for (const Level& level : sortLevels) {
        levels.push_back(app::SortLevel{table->colIdAt(level.colPos), level.ascending});
    }
    std::vector<core::EntityId> order = app::sortedRowOrder(ses(view).model(), *table, levels);

    // The rules first, the reorder last: one undo takes the rows back.
    applyCommand(view, std::make_unique<app::SetTableRulesCommand>(tableId, app::SetTableRulesCommand::Rules::Sort,
        app::sortRulesJson(levels)));
    applyCommand(view, std::make_unique<app::ReorderRowsCommand>(tableId, std::move(order)));
}

static QString filterRuleText(InspectorView* view)
{
    static const char* opLabels[] = {"等于", "不等于", "大于", "小于", "包含", "为空"};
    InspectorState& s = st(view);
    const int op = std::clamp(s.filterOpCombo->currentIndex(), 0, 5);
    QString text = QString("%1 %2").arg(s.filterColumnCombo->currentText(), QString::fromUtf8(opLabels[op]));
    if (op != 5) {
        text += " " + s.filterValueEdit->text();
    }
    return text;
}

static void addFilterRule(InspectorView* view)
{
    InspectorState& s = st(view);
    if (organizeTableId(view) == core::kInvalidId) {
        return;
    }
    auto* item = new QListWidgetItem(filterRuleText(view), s.filterRulesList);
    item->setData(Qt::UserRole, s.filterColumnCombo->currentIndex());
    item->setData(Qt::UserRole + 1, s.filterOpCombo->currentIndex());
    item->setData(Qt::UserRole + 2, s.filterValueEdit->text());
    item->setData(Qt::UserRole + 3, s.filterEnabledSwitch->isChecked());
    item->setData(Qt::UserRole + 4, static_cast<qint64>(ses(view).model().allocId()));
    s.filterRulesList->setCurrentItem(item);
}

static void deleteFilterRule(InspectorView* view)
{
    InspectorState& s = st(view);
    const QList<QListWidgetItem*> selected = s.filterRulesList->selectedItems();
    for (QListWidgetItem* item : selected) {
        delete s.filterRulesList->takeItem(s.filterRulesList->row(item));
    }
}

// One rule against one body row. rules: (colPos, operator, value, enabled).
static bool rowMatchesFilter(InspectorView* view, const core::Table& table, int rowPos,
    const std::vector<std::tuple<int, int, QString, bool>>& rules, bool logicAnd)
{
    bool matched = logicAnd;
    bool any = false;
    for (const auto& [colPos, op, value, enabled] : rules) {
        if (!enabled || colPos < 0 || colPos >= table.colCount()) {
            continue;
        }
        any = true;
        bool hit = false;
        const core::CellValue& cell = table.valueAt(rowPos, colPos);
        if (op == 5) {
            hit = cell.isEmpty();
        } else {
            const QString cellText = QString::fromStdString(displayText(ses(view).model(), cell));
            const QString ruleText = value.trimmed();
            double cellNumber = 0.0;
            double ruleNumber = 0.0;
            const bool numeric = cell.numeric().has_value() && parseNumber(ruleText.toStdString(), ruleNumber);
            cellNumber = cell.numeric().value_or(0.0);
            if (numeric) {
                switch (op) {
                case 0: hit = cellNumber == ruleNumber; break;
                case 1: hit = cellNumber != ruleNumber; break;
                case 2: hit = cellNumber > ruleNumber; break;
                case 3: hit = cellNumber < ruleNumber; break;
                default: hit = cellText.contains(value, Qt::CaseInsensitive); break;
                }
            } else {
                switch (op) {
                case 0: hit = cellText.compare(ruleText, Qt::CaseInsensitive) == 0; break;
                case 1: hit = cellText.compare(ruleText, Qt::CaseInsensitive) != 0; break;
                case 2: hit = cellText.compare(ruleText, Qt::CaseInsensitive) > 0; break;
                case 3: hit = cellText.compare(ruleText, Qt::CaseInsensitive) < 0; break;
                default: hit = cellText.contains(value, Qt::CaseInsensitive); break;
                }
            }
        }
        matched = logicAnd ? matched && hit : matched || hit;
    }
    // Without an enabled rule nothing is hidden.
    return any ? matched : true;
}

static void applyFilter(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::EntityId tableId = organizeTableId(view);
    const core::Table* table = ses(view).model().tableById(tableId);
    if (table == nullptr || s.filterRulesList->count() == 0) {
        return;
    }
    const bool logicAnd = s.filterLogicCombo->currentIndex() == 0;
    std::vector<std::tuple<int, int, QString, bool>> rules;
    core::Json rulesJson = core::Json::object();
    rulesJson.set("logic", logicAnd ? "and" : "or");
    core::Json ruleArray = core::Json::array();
    for (int i = 0; i < s.filterRulesList->count(); ++i) {
        QListWidgetItem* item = s.filterRulesList->item(i);
        const int colPos = std::clamp(item->data(Qt::UserRole).toInt(), 0, table->colCount() - 1);
        rules.emplace_back(colPos, item->data(Qt::UserRole + 1).toInt(), item->data(Qt::UserRole + 2).toString(),
            item->data(Qt::UserRole + 3).toBool());
        core::Json rule = core::Json::object();
        rule.set("id", static_cast<std::int64_t>(item->data(Qt::UserRole + 4).toLongLong()));
        rule.set("colId", static_cast<std::int64_t>(table->colIdAt(colPos)));
        rule.set("op", static_cast<std::int64_t>(item->data(Qt::UserRole + 1).toInt()));
        rule.set("value", item->data(Qt::UserRole + 2).toString().toStdString());
        rule.set("enabled", item->data(Qt::UserRole + 3).toBool());
        ruleArray.push_back(std::move(rule));
    }
    rulesJson.set("rules", std::move(ruleArray));

    // Which body rows stay visible.
    const int headerRows = table->headerRows();
    const int footerRows = table->footerRows();
    std::vector<int> toHide;
    std::vector<int> toShow;
    for (int row = headerRows; row < table->rowCount() - footerRows; ++row) {
        (rowMatchesFilter(view, *table, row, rules, logicAnd) ? toShow : toHide).push_back(row);
    }

    // The rules first, the flags last: one undo takes the rows back.
    applyCommand(view, 
        std::make_unique<app::SetTableRulesCommand>(tableId, app::SetTableRulesCommand::Rules::Filter, rulesJson.dump()));
    if (!toShow.empty()) {
        applyCommand(view, std::make_unique<app::SetRowsFilteredOutCommand>(tableId, toShow, false));
    }
    if (!toHide.empty()) {
        applyCommand(view, std::make_unique<app::SetRowsFilteredOutCommand>(tableId, toHide, true));
    }
}

static void clearFilter(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::EntityId tableId = organizeTableId(view);
    const core::Table* table = ses(view).model().tableById(tableId);
    if (table == nullptr) {
        return;
    }
    std::vector<int> body;
    for (int row = table->headerRows(); row < table->rowCount() - table->footerRows(); ++row) {
        body.push_back(row);
    }
    applyCommand(view, std::make_unique<app::SetTableRulesCommand>(tableId, app::SetTableRulesCommand::Rules::Filter, "[]"));
    applyCommand(view, std::make_unique<app::SetRowsFilteredOutCommand>(tableId, body, false));
    s.filterRulesList->clear();
}

static QString filterRuleListText(InspectorView* view, const core::Table& table, int colPos, const core::Json& rule)
{
    (void)view;
    static const char* opLabels[] = {"等于", "不等于", "大于", "小于", "包含", "为空"};
    const int op = static_cast<int>(rule["op"].toInt());
    QString columnName = QString::fromStdString(table.columnTitle(colPos));
    if (columnName.isEmpty()) {
        columnName = QString("列 %1").arg(QString::fromStdString(core::columnLabel(colPos)));
    }
    QString text = QString("%1 %2").arg(columnName, QString::fromUtf8(opLabels[std::clamp(op, 0, 5)]));
    if (op != 5) {
        text += " " + QString::fromStdString(rule["value"].toString());
    }
    if (!rule["enabled"].toBool(true)) {
        text += " · 停用";
    }
    return text;
}

static void refreshOrganizePage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::EntityId tableId = organizeTableId(view);
    const core::Table* table = ses(view).model().tableById(tableId);
    s.organizeHintLabel->setVisible(table == nullptr);
    s.organizeBody->setVisible(table != nullptr);
    s.organizeBody->setEnabled(table != nullptr);
    if (table == nullptr) {
        return;
    }
    fillColumnCombo(view, *s.sortColumnCombo, *table);
    fillColumnCombo(view, *s.filterColumnCombo, *table);

    // The stored rules come back as list levels.
    s.sortLevelsList->clear();
    if (const auto parsed = core::Json::parse(table->sortRulesJson); parsed && parsed->isArray()) {
        for (const core::Json& rule : parsed->elements()) {
            const int colPos = table->colPos(static_cast<core::EntityId>(rule["colId"].toInt()));
            if (colPos < 0) {
                continue;
            }
            auto* item = new QListWidgetItem(sortLevelText(view, colPos, rule["ascending"].toBool(true)), s.sortLevelsList);
            item->setData(Qt::UserRole, colPos);
            item->setData(Qt::UserRole + 1, rule["ascending"].toBool(true));
        }
    }
    s.filterRulesList->clear();
    if (const auto parsed = core::Json::parse(table->filterRulesJson); parsed && parsed->isObject()) {
        s.filterLogicCombo->setCurrentIndex(parsed.value()["logic"].toString("and") == "or" ? 1 : 0);
        const core::Json& rules = parsed.value()["rules"];
        if (rules.isArray()) {
            for (const core::Json& rule : rules.elements()) {
                const int colPos = table->colPos(static_cast<core::EntityId>(rule["colId"].toInt()));
                if (colPos < 0) {
                    continue;
                }
                auto* item = new QListWidgetItem(filterRuleListText(view, *table, colPos, rule), s.filterRulesList);
                item->setData(Qt::UserRole, colPos);
                item->setData(Qt::UserRole + 1, static_cast<int>(rule["op"].toInt()));
                item->setData(Qt::UserRole + 2, QString::fromStdString(rule["value"].toString()));
                item->setData(Qt::UserRole + 3, rule["enabled"].toBool(true));
                item->setData(Qt::UserRole + 4, static_cast<int>(rule["id"].toInt()));
            }
        }
    }

    s.organizeConditionalEditor->setTable(tableId);
    s.organizeConditionalEditor->setCellSelection(s.selection.cells);
}

// ---------------------------------------------------------------------------------------------
// tab: 文稿 (document settings)
// ---------------------------------------------------------------------------------------------

static void buildDocumentTab(InspectorView* view)
{
    InspectorState& s = st(view);
    s.docTab = new QWidget(view);
    s.docTabLayout = new QVBoxLayout(s.docTab);
    s.docTabLayout->setContentsMargins(10, 10, 10, 10);
    s.docTabLayout->setSpacing(10);

    buildDocumentPage(view);

    auto* divider = new QFrame(s.docTab);
    divider->setFrameShape(QFrame::HLine);
    divider->setStyleSheet("background: #E6E9EF; max-height: 1px; border: none;");
    s.docTabLayout->addWidget(divider);

    auto* entries = new QVBoxLayout; // one under the other: the sidebar is narrow
    entries->setSpacing(6);
    s.scriptLibraryButton = new QPushButton("JS 函数库…", s.docTab);
    s.scriptLibraryButton->setObjectName("scriptLibraryButton");
    s.sqlWorkbenchButton = new QPushButton("SQL 查询…", s.docTab);
    s.sqlWorkbenchButton->setObjectName("sqlWorkbenchButton");
    entries->addWidget(s.scriptLibraryButton);
    entries->addWidget(s.sqlWorkbenchButton);
    s.docTabLayout->addLayout(entries);

    QObject::connect(s.scriptLibraryButton, &QPushButton::clicked, view, [view] { emit view->scriptLibraryRequested(); });
    QObject::connect(s.sqlWorkbenchButton, &QPushButton::clicked, view, [view] { emit view->sqlWorkbenchRequested(); });

    s.mainTabs->addTab(s.docTab, "文稿");
}

static void buildDocumentPage(InspectorView* view)
{
    InspectorState& s = st(view);
    auto* content = new QWidget(view);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(2, 2, 2, 8);
    layout->setSpacing(8);

    layout->addWidget(sectionHeading("文稿", content));
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(8);
    grid->setColumnStretch(1, 1);
    int row = 0;
    const auto docRow = [content, &grid, &row](const QString& label, QWidget* control, bool right) {
        grid->addWidget(fieldLabel(label, content), row, 0);
        if (right) {
            grid->addWidget(control, row, 1, Qt::AlignRight);
        } else {
            grid->addWidget(control, row, 1);
        }
        row++;
    };
    s.docTitleEdit = new QLineEdit(content);
    s.docTitleEdit->setObjectName("docTitleEdit");
    s.docTitleEdit->setPlaceholderText("未命名文稿");
    docRow("标题", s.docTitleEdit, false);
    s.localeCombo = new QComboBox(content);
    s.localeCombo->setObjectName("localeCombo");
    for (const char* locale : {"zh_CN", "en_US", "ja_JP", "de_DE", "fr_FR"}) {
        s.localeCombo->addItem(locale);
    }
    docRow("区域", s.localeCombo, false);
    s.docCurrencyCombo = new QComboBox(content);
    s.docCurrencyCombo->setObjectName("docCurrencyCombo");
    for (const char* code : {"CNY", "USD", "EUR", "JPY", "GBP", "HKD"}) {
        s.docCurrencyCombo->addItem(code);
    }
    docRow("默认货币", s.docCurrencyCombo, false);
    s.docFontCombo = new QComboBox(content);
    s.docFontCombo->setObjectName("docFontCombo");
    s.docFontCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    s.docFontCombo->setMinimumContentsLength(8);
    s.docFontCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    s.docFontCombo->addItems(QFontDatabase::families());
    docRow("默认字体", s.docFontCombo, false);
    s.docFontSizeSpin = new QDoubleSpinBox(content);
    s.docFontSizeSpin->setObjectName("docFontSizeSpin");
    s.docFontSizeSpin->setRange(1.0, 100.0);
    s.docFontSizeSpin->setDecimals(1);
    s.docFontSizeSpin->setSuffix(" pt");
    docRow("字号", s.docFontSizeSpin, false);
    s.autoRecalcSwitch = new SwitchButton(content);
    s.autoRecalcSwitch->setObjectName("autoRecalcSwitch");
    docRow("自动重新计算", s.autoRecalcSwitch, true);
    s.jsTimeoutSpin = new QSpinBox(content);
    s.jsTimeoutSpin->setObjectName("jsTimeoutSpin");
    s.jsTimeoutSpin->setRange(100, 600000);
    s.jsTimeoutSpin->setSingleStep(100);
    s.jsTimeoutSpin->setSuffix(" ms");
    docRow("JS 超时", s.jsTimeoutSpin, false);
    s.sqlTimeoutSpin = new QSpinBox(content);
    s.sqlTimeoutSpin->setObjectName("sqlTimeoutSpin");
    s.sqlTimeoutSpin->setRange(100, 600000);
    s.sqlTimeoutSpin->setSingleStep(100);
    s.sqlTimeoutSpin->setSuffix(" ms");
    docRow("SQL 超时", s.sqlTimeoutSpin, false);
    layout->addLayout(grid);
    layout->addStretch(1);

    s.documentPage = makeScroller(content);
    s.docTabLayout->addWidget(s.documentPage, 1);

    QObject::connect(s.docTitleEdit, &QLineEdit::editingFinished, view, [view] {
        InspectorState& state = st(view);
        applySettings(view, [&state](core::DocumentSettings& settings) { settings.title = state.docTitleEdit->text().toStdString(); });
    });
    QObject::connect(s.localeCombo, &QComboBox::currentIndexChanged, view, [view](int index) {
        applySettings(view, [index](core::DocumentSettings& settings) {
            const char* locales[] = {"zh_CN", "en_US", "ja_JP", "de_DE", "fr_FR"};
            settings.locale = locales[std::clamp(index, 0, 4)];
        });
    });
    QObject::connect(s.docCurrencyCombo, &QComboBox::currentIndexChanged, view, [view](int) {
        applySettings(view, [view](core::DocumentSettings& settings) {
            settings.defaultCurrency = st(view).docCurrencyCombo->currentText().toStdString();
        });
    });
    QObject::connect(s.docFontCombo, &QComboBox::activated, view, [view](int index) {
        if (index < 0) {
            return;
        }
        applySettings(view, [view, index](core::DocumentSettings& settings) {
            settings.defaultFontFamily = st(view).docFontCombo->itemText(index).toStdString();
        });
    });
    QObject::connect(s.docFontSizeSpin, &QDoubleSpinBox::editingFinished, view, [view] {
        applySettings(view, [view](core::DocumentSettings& settings) { settings.defaultFontSize = st(view).docFontSizeSpin->value(); });
    });
    QObject::connect(s.autoRecalcSwitch, &SwitchButton::toggled, view, [view](bool on) {
        applySettings(view, [on](core::DocumentSettings& settings) { settings.autoRecalc = on; });
    });
    QObject::connect(s.jsTimeoutSpin, &QSpinBox::editingFinished, view, [view] {
        applySettings(view, [view](core::DocumentSettings& settings) { settings.jsTimeoutMs = st(view).jsTimeoutSpin->value(); });
    });
    QObject::connect(s.sqlTimeoutSpin, &QSpinBox::editingFinished, view, [view] {
        applySettings(view, [view](core::DocumentSettings& settings) { settings.sqlTimeoutMs = st(view).sqlTimeoutSpin->value(); });
    });
}

static void applySettings(InspectorView* view, const std::function<void(core::DocumentSettings&)>& change)
{
    InspectorState& s = st(view);
    if (s.loading || s.executing) {
        return;
    }
    core::DocumentSettings settings = ses(view).model().settings();
    change(settings);
    if (settings == ses(view).model().settings()) {
        return;
    }
    if (applyCommand(view, std::make_unique<app::SetDocumentSettingsCommand>(settings))) {
        // The engines pick the new limits up at once (like a loaded document).
        ses(view).formulaSettings().jsTimeoutMs = settings.jsTimeoutMs;
        ses(view).setAutoRecalc(settings.autoRecalc);
        ses(view).setSqlTimeoutMs(settings.sqlTimeoutMs);
    }
}

static void refreshDocumentPage(InspectorView* view)
{
    InspectorState& s = st(view);
    const core::DocumentSettings settings = ses(view).model().settings();
    if (s.docTitleEdit->text().toStdString() != settings.title) {
        s.docTitleEdit->setText(QString::fromStdString(settings.title));
    }
    const QStringList locales{"zh_CN", "en_US", "ja_JP", "de_DE", "fr_FR"};
    const int localeIndex = locales.indexOf(QString::fromStdString(settings.locale));
    s.localeCombo->setCurrentIndex(localeIndex >= 0 ? localeIndex : 0);
    s.docCurrencyCombo->setCurrentText(QString::fromStdString(settings.defaultCurrency));
    if (!settings.defaultFontFamily.empty()) {
        const int index = s.docFontCombo->findText(QString::fromStdString(settings.defaultFontFamily));
        if (index >= 0) {
            s.docFontCombo->setCurrentIndex(index);
        }
    }
    s.docFontSizeSpin->setValue(settings.defaultFontSize);
    s.autoRecalcSwitch->setChecked(settings.autoRecalc);
    s.jsTimeoutSpin->setValue(settings.jsTimeoutMs);
    s.sqlTimeoutSpin->setValue(settings.sqlTimeoutMs);
}

// ---------------------------------------------------------------------------------------------
// refresh
// ---------------------------------------------------------------------------------------------

void InspectorView::setSelection(const SelectionState& selection)
{
    InspectorView* view = this;
    InspectorState& s = st(view);
    s.selection = selection;
    rebuildFormatPages(view);
    refreshAll(view);
}

void InspectorView::documentChanged(const std::vector<core::DocumentChangeEvent>& /*events*/)
{
    InspectorView* view = this;
    handleDocumentChanged(view);
}

static void refreshAll(InspectorView* view)
{
    InspectorState& s = st(view);
    s.loading = true;
    refreshTablePage(view);
    refreshColumnPage(view);
    refreshCellPage(view);
    refreshTextPage(view);
    refreshArrangePage(view);
    refreshChartPage(view);
    refreshSeriesPage(view);
    refreshShapePage(view);
    refreshImagePage(view);
    refreshQueryPages(view);
    refreshDocumentPage(view);
    s.loading = false;
    // The organize tab reads rules and rebuilds lists; the conditional
    // editors refresh through their setTable() calls above.
    refreshOrganizePage(view);
}

} // namespace ousia::ui
