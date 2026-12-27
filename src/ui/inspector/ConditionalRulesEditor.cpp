#include "ui/inspector/ConditionalRulesEditor.h"

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "ui/inspector/InspectorWidgets.h"
#include "ui/Theme.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include <iterator>
#include <optional>

namespace ousia::ui {

using core::Json;

namespace {

// The predicates of a rule, with their persistent names (conditional_rules.rule_kind).
struct RuleKind {
    const char* name;
    const char* label;
};

constexpr RuleKind kRuleKinds[] = {
    {"gt", "大于"}, {"lt", "小于"}, {"eq", "等于"}, {"ne", "不等于"}, {"between", "介于"}, {"contains", "包含"},
};

const char* kindNameOf(int index)
{
    return index >= 0 && index < static_cast<int>(std::size(kRuleKinds)) ? kRuleKinds[index].name : "gt";
}

QString kindLabelOf(std::string_view name)
{
    for (const RuleKind& kind : kRuleKinds) {
        if (name == kind.name) {
            return QString::fromUtf8(kind.label);
        }
    }
    return "大于";
}

int kindIndexOf(std::string_view name)
{
    for (int i = 0; i < static_cast<int>(std::size(kRuleKinds)); ++i) {
        if (name == kRuleKinds[i].name) {
            return i;
        }
    }
    return 0;
}

bool isBetweenKind(const core::Json& rule)
{
    return rule["kind"].toString() == "between";
}

// "min, max" of a between rule; the first bound otherwise.
std::string exprOf(const core::Json& rule)
{
    return rule["expr"].toString();
}

// Colour of the style a rule highlights with; empty when unset or unknown.
std::string styleColorOf(app::DocumentSession& session, const core::Json& rule, bool background)
{
    const auto styleId = static_cast<std::int32_t>(rule["styleId"].toInt());
    if (const core::CellStyle* style = session.model().styles().find(styleId)) {
        return background ? style->bgColor : style->textColor;
    }
    return {};
}

// Splits a between rule's expr into its two bounds.
void splitBetween(const std::string& expr, QString& first, QString& second)
{
    const auto comma = expr.find(", ");
    if (comma != std::string::npos) {
        first = QString::fromStdString(expr.substr(0, comma));
        second = QString::fromStdString(expr.substr(comma + 2));
    } else {
        first = QString::fromStdString(expr);
        second = QString();
    }
}

} // namespace

ConditionalRulesEditor::ConditionalRulesEditor(app::DocumentSession& session, QWidget* parent)
    : QWidget(parent)
    , session_(session)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto* headingRow = new QHBoxLayout;
    headingRow->addWidget(sectionHeading("条件高亮", this), 1);
    auto* addButton = miniButton("添加", this);
    addButton->setObjectName("ruleAddButton");
    auto* deleteButton = miniButton("删除", this);
    deleteButton->setObjectName("ruleDeleteButton");
    headingRow->addWidget(addButton);
    headingRow->addWidget(deleteButton);
    layout->addLayout(headingRow);

    ruleList_ = new QListWidget(this);
    ruleList_->setObjectName("conditionalRuleList");
    ruleList_->setFont(theme().sans(theme().chromeFontSize + 0.5));
    ruleList_->setMinimumHeight(58);
    ruleList_->setMaximumHeight(96);
    layout->addWidget(ruleList_);

    auto* grid = new QVBoxLayout;
    grid->setSpacing(4);

    auto* scopeRow = new QHBoxLayout;
    scopeRow->addWidget(fieldLabel("适用范围", this));
    scopeCombo_ = new QComboBox(this);
    scopeCombo_->setObjectName("ruleScopeCombo");
    scopeCombo_->addItem("选择的单元格");
    scopeCombo_->addItem("整个表格体");
    scopeRow->addWidget(scopeCombo_, 1);
    grid->addLayout(scopeRow);

    auto* kindRow = new QHBoxLayout;
    kindRow->addWidget(fieldLabel("条件", this));
    kindCombo_ = new QComboBox(this);
    kindCombo_->setObjectName("ruleKindCombo");
    for (const RuleKind& kind : kRuleKinds) {
        kindCombo_->addItem(QString::fromUtf8(kind.label));
    }
    kindRow->addWidget(kindCombo_, 1);
    grid->addLayout(kindRow);

    auto* valueRow = new QHBoxLayout;
    valueRow->addWidget(fieldLabel("值", this));
    valueEdit_ = new QLineEdit(this);
    valueEdit_->setObjectName("ruleValueEdit");
    valueRow->addWidget(valueEdit_, 1);
    value2Edit_ = new QLineEdit(this);
    value2Edit_->setObjectName("ruleValue2Edit");
    value2Edit_->setPlaceholderText("至");
    value2Edit_->setMaximumWidth(72);
    valueRow->addWidget(value2Edit_);
    grid->addLayout(valueRow);

    auto* bgRow = new QHBoxLayout;
    bgRow->setSpacing(6);
    bgRow->addWidget(fieldLabel("背景色", this));
    bgRow->addStretch(1);
    bgColorButton_ = new ColorPickButton(this);
    bgColorButton_->setObjectName("ruleBgButton");
    bgRow->addWidget(bgColorButton_);
    grid->addLayout(bgRow);

    auto* textRow = new QHBoxLayout;
    textRow->setSpacing(6);
    textRow->addWidget(fieldLabel("文字色", this));
    textRow->addStretch(1);
    textColorButton_ = new ColorPickButton(this);
    textColorButton_->setObjectName("ruleTextButton");
    textRow->addWidget(textColorButton_);
    grid->addLayout(textRow);

    auto* enabledRow = new QHBoxLayout;
    enabledRow->addWidget(fieldLabel("启用", this));
    enabledSwitch_ = new SwitchButton(this);
    enabledSwitch_->setObjectName("ruleEnabledSwitch");
    enabledRow->addWidget(enabledSwitch_);
    enabledRow->addStretch(1);
    grid->addLayout(enabledRow);

    layout->addLayout(grid);

    auto* saveRow = new QHBoxLayout;
    hintLabel_ = new QLabel(this);
    hintLabel_->setFont(theme().sans(theme().chromeFontSize));
    hintLabel_->setStyleSheet("color: #6B7280;");
    saveRow->addWidget(hintLabel_, 1);
    auto* saveButton = new QPushButton("保存规则", this);
    saveButton->setObjectName("ruleSaveButton");
    saveRow->addWidget(saveButton);
    layout->addLayout(saveRow);

    connect(ruleList_, &QListWidget::currentRowChanged, this, [this](int row) {
        current_ = row;
        loadRule(row);
    });
    connect(addButton, &QToolButton::clicked, this, [this] { addRule(); });
    connect(deleteButton, &QToolButton::clicked, this, [this] { deleteRule(); });
    connect(saveButton, &QPushButton::clicked, this, [this] { saveRules(); });

    const auto sync = [this] { syncDraft(); };
    connect(scopeCombo_, &QComboBox::currentIndexChanged, this, sync);
    connect(kindCombo_, &QComboBox::currentIndexChanged, this, sync);
    connect(valueEdit_, &QLineEdit::textEdited, this, sync);
    connect(value2Edit_, &QLineEdit::textEdited, this, sync);
    connect(bgColorButton_, &ColorPickButton::colorPicked, this, sync);
    connect(textColorButton_, &ColorPickButton::colorPicked, this, sync);
    connect(enabledSwitch_, &SwitchButton::toggled, this, sync);

    loadRule(-1);
}

void ConditionalRulesEditor::setTable(core::EntityId tableId)
{
    tableId_ = tableId;
    setEnabled(tableId != core::kInvalidId);
    refresh();
}

void ConditionalRulesEditor::setCellSelection(const std::optional<CellRange>& cells)
{
    cells_ = cells;
    // Scope "选择的单元格" needs a selection; fall back to the whole body.
    if (!cells_.has_value() && scopeCombo_->currentIndex() == 0) {
        loading_ = true;
        scopeCombo_->setCurrentIndex(1);
        loading_ = false;
    }
}

void ConditionalRulesEditor::refresh()
{
    rules_.clear();
    if (const core::Table* table = session_.model().tableById(tableId_)) {
        if (const auto parsed = Json::parse(table->conditionalRulesJson); parsed && parsed->isArray()) {
            for (const core::Json& entry : parsed->elements()) {
                if (entry.isObject() && entry["id"].toInt() != 0) {
                    rules_.push_back(entry);
                }
            }
        }
    }
    rebuildList();
}

void ConditionalRulesEditor::rebuildList()
{
    loading_ = true;
    ruleList_->clear();
    for (const core::Json& rule : rules_) {
        ruleList_->addItem(describeRule(rule));
    }
    current_ = ruleList_->count() > 0 ? 0 : -1;
    if (current_ >= 0) {
        ruleList_->setCurrentRow(current_);
    }
    loading_ = false;
    loadRule(current_);
}

QString ConditionalRulesEditor::describeRule(const core::Json& rule) const
{
    // "大于 100 · 启用" with a mark when the rule carries its own colours.
    QString label = kindLabelOf(rule["kind"].toString()) + " " + QString::fromStdString(exprOf(rule));
    if (!styleColorOf(session_, rule, true).empty() || !styleColorOf(session_, rule, false).empty()) {
        label.prepend("▉ ");
    }
    if (!rule["enabled"].toBool(true)) {
        label += " · 停用";
    }
    const bool wholeBody = !rule.contains("scope") || rule["scope"].empty();
    if (!wholeBody) {
        label += " · 所选单元格";
    }
    return label;
}

void ConditionalRulesEditor::loadRule(int row)
{
    loading_ = true;
    if (row < 0 || row >= static_cast<int>(rules_.size())) {
        // The editors hold a fresh draft until 添加 writes it into the list.
        scopeCombo_->setEnabled(cells_.has_value());
        kindCombo_->setCurrentIndex(0);
        valueEdit_->clear();
        value2Edit_->clear();
        value2Edit_->setVisible(false);
        bgColorButton_->setColor(QColor());
        textColorButton_->setColor(QColor());
        enabledSwitch_->setChecked(true);
    } else {
        const core::Json& rule = rules_[static_cast<std::size_t>(row)];
        const bool wholeBody = !rule.contains("scope") || rule["scope"].empty();
        scopeCombo_->setEnabled(true);
        scopeCombo_->setCurrentIndex(wholeBody ? 1 : 0);
        const int kind = kindIndexOf(rule["kind"].toString());
        kindCombo_->setCurrentIndex(kind);
        const std::string expr = exprOf(rule);
        const bool between = isBetweenKind(rule);
        if (between) {
            QString first;
            QString second;
            splitBetween(expr, first, second);
            valueEdit_->setText(first);
            value2Edit_->setText(second);
        } else {
            valueEdit_->setText(QString::fromStdString(expr));
            value2Edit_->clear();
        }
        value2Edit_->setVisible(between);
        const std::string background = styleColorOf(session_, rule, true);
        const std::string foreground = styleColorOf(session_, rule, false);
        bgColorButton_->setColor(background.empty() ? QColor() : QColor(QString::fromStdString(background)));
        textColorButton_->setColor(foreground.empty() ? QColor() : QColor(QString::fromStdString(foreground)));
        enabledSwitch_->setChecked(rule["enabled"].toBool(true));
    }
    loading_ = false;
}

void ConditionalRulesEditor::syncDraft()
{
    if (loading_ || current_ < 0 || current_ >= static_cast<int>(rules_.size())) {
        return;
    }
    loading_ = true;
    Json& rule = rules_[static_cast<std::size_t>(current_)];
    const int kind = kindCombo_->currentIndex();
    rule["kind"] = std::string(kindNameOf(kind));
    const bool between = kind == kindIndexOf("between");
    value2Edit_->setVisible(between);
    if (between) {
        rule["expr"] = (valueEdit_->text() + ", " + value2Edit_->text()).toStdString();
    } else {
        rule["expr"] = valueEdit_->text().toStdString();
    }
    rule["enabled"] = enabledSwitch_->isChecked();
    if (scopeCombo_->currentIndex() == 0 && cells_.has_value()) {
        // The chosen cells by row/column id.
        if (const core::Table* table = session_.model().tableById(tableId_)) {
            Json scope = Json::object();
            Json rows = Json::array();
            for (int row = cells_->row1; row <= cells_->row2; ++row) {
                if (table->rowIdAt(row) != core::kInvalidId) {
                    rows.push_back(static_cast<std::int64_t>(table->rowIdAt(row)));
                }
            }
            Json cols = Json::array();
            for (int col = cells_->col1; col <= cells_->col2; ++col) {
                if (table->colIdAt(col) != core::kInvalidId) {
                    cols.push_back(static_cast<std::int64_t>(table->colIdAt(col)));
                }
            }
            scope["rows"] = std::move(rows);
            scope["cols"] = std::move(cols);
            rule["scope"] = std::move(scope);
        }
    } else {
        rule.erase("scope");
    }

    // The colours live in an interned style; a colour that is not set clears it.
    core::CellStyle style;
    if (bgColorButton_->color().isValid()) {
        style.bgColor = bgColorButton_->color().name(QColor::HexRgb).toStdString();
    }
    if (textColorButton_->color().isValid()) {
        style.textColor = textColorButton_->color().name(QColor::HexRgb).toStdString();
    }
    if (!style.bgColor.empty() || !style.textColor.empty()) {
        rule["styleId"] = static_cast<std::int64_t>(session_.model().internStyle(style));
    } else {
        rule["styleId"] = std::int64_t{0};
    }

    ruleList_->item(current_)->setText(describeRule(rule));
    loading_ = false;
}

void ConditionalRulesEditor::addRule()
{
    Json rule = Json::object();
    rule["id"] = static_cast<std::int64_t>(session_.model().allocId());
    rule["priority"] = static_cast<std::int64_t>(rules_.size());
    rule["kind"] = std::string("gt");
    rule["expr"] = std::string("100");
    rule["enabled"] = true;
    rule["styleId"] = std::int64_t{0};
    rules_.push_back(std::move(rule));

    loading_ = true;
    ruleList_->addItem(describeRule(rules_.back()));
    loading_ = false;
    current_ = static_cast<int>(rules_.size()) - 1;
    ruleList_->setCurrentRow(current_);
}

void ConditionalRulesEditor::deleteRule()
{
    if (current_ < 0 || current_ >= static_cast<int>(rules_.size())) {
        return;
    }
    rules_.erase(rules_.begin() + current_);
    rebuildList();
}

void ConditionalRulesEditor::saveRules()
{
    if (tableId_ == core::kInvalidId) {
        return;
    }
    // Priorities follow the list order.
    for (std::size_t i = 0; i < rules_.size(); ++i) {
        rules_[i]["priority"] = static_cast<std::int64_t>(i);
    }
    Json array = Json::array();
    for (const core::Json& rule : rules_) {
        array.push_back(rule);
    }
    session_.execute(
        std::make_unique<app::SetTableRulesCommand>(tableId_, app::SetTableRulesCommand::Rules::Conditional, array.dump()));
    hintLabel_->setText(rules_.empty() ? "没有规则" : QString("已保存 %1 条规则").arg(rules_.size()));
}

} // namespace ousia::ui
