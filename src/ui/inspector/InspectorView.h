#pragma once

#include "core/model/Document.h"
#include "ui/Selection.h"

#include <QWidget>

#include <vector>

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// The right-hand sidebar (PRD section 2.1.5) with the three tabs
// 格式 / 整理 / 文稿. It reads the document through the session and changes
// it only through commands, so every change is undoable and persisted.
class InspectorView : public QWidget {
    Q_OBJECT

public:
    explicit InspectorView(app::DocumentSession& session, QWidget* parent = nullptr);
    ~InspectorView() override;

    // What is selected on the canvas. The format tab shows the panels that
    // fit it: cells of a table -> 表格 / 列 / 单元格 / 文本 / 排列; a chart
    // -> 图表 / 系列数据 / 排列; a text box -> 文本 / 排列; a shape or a
    // picture -> 样式 / 排列; nothing -> the document panels.
    void setSelection(const SelectionState& selection);

public slots:
    // The model changed: every widget that shows model state re-reads it.
    void documentChanged(const std::vector<core::DocumentChangeEvent>& events);

signals:
    // A command changed what should be selected (a row was inserted, an
    // object was created): the canvas selects this instead.
    void selectionRequested(const SelectionState& selection);
    // Bring an object into view.
    void focusRequested(core::EntityId objectId);
    // The formula of the column *col* of the table *tableId* is to be edited:
    // the canvas opens its floating column formula editor.
    void columnFormulaRequested(core::EntityId tableId, int col);
    // The entry points of the document panel.
    void scriptLibraryRequested();
    void sqlWorkbenchRequested();
};

} // namespace ousia::ui
