#pragma once

#include "core/model/Document.h"

#include <QMainWindow>
#include <QHash>
#include <QPointF>
#include <QString>

#include <functional>
#include <memory>
#include <string>

class QAction;
class QCloseEvent;
class QSplitter;

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

class CanvasArea;
class InspectorView;
class ScriptLibraryView;
class SqlWorkbenchView;
class ClipboardService;
class SummaryBar;

// The application window (PRD section 2): the menu bar, the toolbar with the
// sheet tabs below it, the canvas (or a tool page) with the inspector on its
// right, and the summary bar. It wires them to the session and runs what the
// menus, the toolbar and the shortcuts ask for. What can go onto the canvas is
// inserted from the 插入 menu; the toolbar holds only the tools.
class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(app::DocumentSession& session, QWidget* parent = nullptr);
    ~MainWindow() override;

    CanvasArea& canvas() { return *canvas_; }
    InspectorView& inspector() { return *inspector_; }
    ScriptLibraryView& scriptLibrary() { return *scriptLibrary_; }
    SqlWorkbenchView& sqlWorkbench() { return *sqlWorkbench_; }
    bool isInspectorShown() const;
    void setInspectorShown(bool shown);

    // The actions of the menus and the toolbar, by object name: "new", "open",
    // "save", "saveAs", "reload", "quit", "undo", "redo", "cut", "copy",
    // "paste", "delete", "selectAll", "mergeCells", "unmergeCells", "find",
    // "bold", "italic", "underline", "insertTable", "insertChart",
    // "insertText", "insertShape:<kind>", "insertImage", "insertQueryTable",
    // "insertRowsAbove", "insertRowsBelow", "insertColsLeft",
    // "insertColsRight", "deleteRows", "deleteCols", "zoomIn", "zoomOut",
    // "zoomFit", "toggleInspector", "scriptLibrary", "sqlWorkbench",
    // "recalculateNow", "exportCsv", "exportJson", "exportPdf", "exportPng",
    // "exportSvg", "importFile", "about", "shortcuts", "newSheet",
    // "renameSheet", "duplicateSheet", "deleteSheet", "exportSheetCsv",
    // "hideRows", "hideCols", "showRows", "showCols", "toFooterRows", "toBodyRows",
    // "sortAscending", "sortDescending", "bringToFront", "sendToBack",
    // "bringForward", "sendBackward", "lockObjects", "unlockObjects",
    // "duplicateObjects", "editColumnFormula", "clearColumnFormula". Null when unknown.
    QAction* action(const QString& name) const;

    // ---- files, without asking for a path ------------------------------------------------
    bool saveToFile(const std::string& path, std::string* error = nullptr);
    // Exports one table (kInvalidId: the table that has the focus).
    bool exportCsv(core::EntityId tableId, const std::string& path, std::string* error = nullptr);
    bool exportJson(core::EntityId tableId, const std::string& path, std::string* error = nullptr);
    bool exportPdf(const std::string& path, std::string* error = nullptr);
    bool exportPng(const std::string& path, std::string* error = nullptr);
    bool exportSvg(const std::string& path, std::string* error = nullptr);
    bool exportDocumentJson(const std::string& path, std::string* error = nullptr);
    // A CSV, TSV or JSON file becomes a new table of the active sheet.
    bool importFromFile(const std::string& path, std::string* error = nullptr);
    // Puts a picture in the document and a picture object on the sheet at
    // *position*. Returns the object's id, kInvalidId on failure.
    core::EntityId insertImageFile(const std::string& path, const QPointF& position, std::string* error = nullptr);

    // An untitled document that was changed asks before it is dropped;
    // false when the user chose to stay.
    bool maybeSave();

    // True once an edit (a cell editor, a dialog) is open and commands
    // from the menus should wait.
    bool isEditing() const { return editing_; }

public slots:
    void newDocument();
    bool openFile(const std::string& path);
    bool saveDocument();
    bool saveDocumentAs();
    void showScriptLibrary();
    void showSqlWorkbench();

signals:
    // Something the user should see; shown in the summary bar.
    void messageRaised(const QString& text);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildMenus();
    void buildToolBar();
    void wireSession();
    void updateTitle();
    void updateActions();
    void showMessages(const QString& text);

    // *icon*, when given, names one of objectIcon()'s kinds for the action.
    QAction* addMenuAction(QMenu* menu, const QString& name, const QString& text, const QKeySequence& shortcut = {},
        bool checkable = false, const QString& icon = {});
    // The table that has the focus, if it is an editable one.
    core::Table* focusTable() const;
    // The keys of the selected cells, in row-major order.
    std::vector<core::CellKey> selectedKeys() const;
    // What a cell looks like: its own style over the row's over the column's.
    core::CellStyle effectiveStyle(const core::Table& table, int row, int col) const;
    void insertObject(std::unique_ptr<core::CanvasObject> object, const QString& failure);
    void insertTable();
    void insertChart();
    void insertText();
    void insertShape(const QString& kind);
    void insertQueryTable();
    void insertRows(bool above);
    void insertColumns(bool left);
    void deleteAxis(bool rows);
    void toggleStyle(void (*change)(core::CellStyle&));
    void exportWithDialog(const std::function<bool(const std::string&, std::string*)>& writer, const QString& caption,
        const QString& filter, const QString& suffix);
    void exportTableWithDialog(bool csv);
    void openFindDialog();
    void showToolPage(int index);
    // ---- sheets and objects -------------------------------------------------------------
    void addSheet();
    void renameSheet();
    void duplicateSheet(core::EntityId sheetId);
    void deleteSheet(core::EntityId sheetId);
    // The objects the object commands act on, and the selected row or column positions.
    std::vector<core::EntityId> objectTargets() const;
    std::vector<int> selectedPositions(bool rows) const;
    // Every table of the sheet *sheetId* (the current one when kInvalidId) as
    // its own CSV file in a folder the user picks (one table: a file).
    void exportSheetCsv(core::EntityId sheetId = core::kInvalidId);
    // The menu of what is selected on the canvas (cells, rows, columns, objects).
    void showCanvasContextMenu();
    // Copies of the selected objects, or of the table of the selected cells,
    // 20 px down and to the right.
    void duplicateObjects();
    // Stacks the selected objects relative to the rest of the sheet.
    void restackObjects(const QString& how); // bringToFront | sendToBack | bringForward | sendBackward
    void setObjectsLocked(bool locked);
    // ---- rows and columns -----------------------------------------------------------------
    void setAxisHidden(bool rows); // false: columns
    void showHiddenAxis(bool rows);
    void convertRowsToBand(const QString& band); // footer | body
    void sortByColumn(bool descending);
    // The formula of the selected column, or of the column of the current
    // cell: a formula is a property of the column (doc 04 section 2.1).
    void editSelectedColumnFormula();
    void clearSelectedColumnFormula();
    void applyStyleToSelection(const core::CellStyle& style);
    void copySelection(bool cut);
    void pasteClipboard();
    void showAbout() const;
    void showShortcuts() const;

    app::DocumentSession& session_;
    QSplitter* splitter_ = nullptr;
    CanvasArea* canvas_ = nullptr;
    QWidget* inspectorPane_ = nullptr;
    InspectorView* inspector_ = nullptr;
    ScriptLibraryView* scriptLibrary_ = nullptr;
    SqlWorkbenchView* sqlWorkbench_ = nullptr;
    ClipboardService* clipboard_ = nullptr;
    SummaryBar* summary_ = nullptr;
    QHash<QString, QAction*> actions_;
    // The sheet a tool page took the place of.
    core::EntityId lastSheet_ = core::kInvalidId;
    bool editing_ = false;
};

} // namespace ousia::ui
