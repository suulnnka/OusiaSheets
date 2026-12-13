#pragma once

#include "core/model/Document.h"

#include <QStringList>
#include <QWidget>

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// The tabs under the toolbar (PRD section 2.1.2): a "+" on the left, one tab
// per sheet in document order, then one tab per tool page (the JS function
// library, the SQL workbench). Double-clicking renames, the context menu
// offers rename, duplication, deletion and export, dragging reorders. The bar only asks; the window
// runs the commands and tells the bar what is current.
class SheetTabBar : public QWidget {
    Q_OBJECT

public:
    explicit SheetTabBar(app::DocumentSession& session, QStringList tools, QWidget* parent = nullptr);
    ~SheetTabBar() override;

    // Re-reads the sheets (after a change or a replaced document).
    void reload();
    // Marks the sheet (or the tool of *toolIndex*) as the one being shown;
    // *toolIndex* -1 means a sheet is shown.
    void setCurrentSheet(core::EntityId sheetId);
    void setCurrentTool(int toolIndex);

    QSize sizeHint() const override;

signals:
    void sheetSelected(core::EntityId sheetId);
    void toolSelected(int toolIndex);
    void newSheetRequested();
    void sheetRenamed(core::EntityId sheetId, const QString& name);
    void sheetDeleteRequested(core::EntityId sheetId);
    void sheetDuplicateRequested(core::EntityId sheetId);
    // *asPdf* false: every table as a CSV file; true: the sheet as a PDF.
    void sheetExportRequested(core::EntityId sheetId, bool asPdf);
    void sheetReordered(core::EntityId sheetId, int newIndex);

private:
    class Tabs;

    app::DocumentSession& session_;
    QStringList tools_;
    Tabs* tabs_ = nullptr;
    core::EntityId currentSheet_ = core::kInvalidId;
    int currentTool_ = -1;
};

} // namespace ousia::ui
