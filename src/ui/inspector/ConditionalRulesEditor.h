#pragma once

#include "core/model/Document.h"
#include "ui/Selection.h"

#include <QWidget>

#include <optional>
#include <vector>

class QComboBox;
class QLabel;
class QListWidget;
class QLineEdit;
class QPlainTextEdit;

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

class ColorPickButton;
class SwitchButton;

// The 条件高亮 editor of the inspector, shared by the 单元格 panel and the
// 整理 tab. It lists the table's rules (Table::conditionalRulesJson), lets the
// user edit scope, predicate and highlight style, and stores them with
// SetTableRulesCommand. The JSON shape is the one documented in
// storage/DocumentRepository.h; a "between" rule keeps both bounds in `expr`
// as "min, max" so the document round-trip keeps them.
class ConditionalRulesEditor : public QWidget {
    Q_OBJECT

public:
    ConditionalRulesEditor(app::DocumentSession& session, QWidget* parent = nullptr);

    // The table whose rules are edited; kInvalidId disables the editor.
    void setTable(core::EntityId tableId);
    // The cell selection that "选择的单元格" refers to.
    void setCellSelection(const std::optional<CellRange>& cells);
    // Re-reads the rules from the model.
    void refresh();

private:
    void rebuildList();
    // Loads the rule at *row* into the editors (no rule: default draft).
    void loadRule(int row);
    // Writes the editors back into the draft rule and updates its list entry.
    void syncDraft();
    void addRule();
    void deleteRule();
    void saveRules();

    // The current draft as display text of the list.
    QString describeRule(const core::Json& rule) const;

    app::DocumentSession& session_;
    core::EntityId tableId_ = core::kInvalidId;
    std::optional<CellRange> cells_;
    std::vector<core::Json> rules_;
    int current_ = -1;
    bool loading_ = false;

    QListWidget* ruleList_ = nullptr;
    QComboBox* scopeCombo_ = nullptr;
    QComboBox* kindCombo_ = nullptr;
    QLineEdit* valueEdit_ = nullptr;
    QLineEdit* value2Edit_ = nullptr;
    ColorPickButton* bgColorButton_ = nullptr;
    ColorPickButton* textColorButton_ = nullptr;
    SwitchButton* enabledSwitch_ = nullptr;
    QLabel* hintLabel_ = nullptr;
};

} // namespace ousia::ui
