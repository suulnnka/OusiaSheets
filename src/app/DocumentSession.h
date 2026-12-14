#pragma once

#include "app/CommandStack.h"
#include "app/RecalcCoordinator.h"
#include "app/SqlQueryRunner.h"
#include "formula/FormulaEngine.h"
#include "sql/SqlQueryEngine.h"
#include "storage/DocumentRepository.h"

#include <QObject>
#include <QString>
#include <QTimer>

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace ousia::app {

// One open document: the model, its file, the formula and SQL engines and
// the undo stack (doc 02 sections 4 and 5). It is the single source of
// change for the UI:
//
//   UI -> session.execute(command) -> model change -> recalculation
//      -> persisted in one SQLite transaction -> documentChanged(events)
//
// Every change is written to the file of the document at once (WAL), so a
// filed document is never out of date; only an untitled one can be "unsaved".
// The session belongs to one thread, the one that owns the document.
class DocumentSession : public QObject, private core::DocumentChangeEventSink, private RecalcCoordinator::Listener {
    Q_OBJECT

public:
    explicit DocumentSession(QObject* parent = nullptr);
    ~DocumentSession() override;

    core::DocumentModel& model() { return model_; }
    const core::DocumentModel& model() const { return model_; }
    formula::FormulaEngine& formulas() { return *formulas_; }
    sql::SqlQueryEngine& sql() { return *sql_; }
    CommandStack& commands() { return *commands_; }

    // ---- files ------------------------------------------------------------------------
    // A new untitled document: one sheet with a small table. Nothing is
    // written until saveAs().
    bool newDocument(std::string* error = nullptr);
    bool open(const std::string& path, std::string* error = nullptr);
    // Rewrites the whole document into its file.
    bool save(std::string* error = nullptr);
    // Creates *path* with the whole document; from then on every change is
    // persisted into it.
    bool saveAs(const std::string& path, std::string* error = nullptr);
    // Reads the file again, dropping the undo stack.
    bool reload(std::string* error = nullptr);

    bool hasFile() const { return !path_.empty(); }
    std::string path() const { return path_; }
    // An untitled document that was changed: the window title marks it and
    // closing it asks.
    bool needsSave() const { return dirty_; }
    // File name, else the document title, else "未命名".
    std::string displayTitle() const;

    // ---- commands ---------------------------------------------------------------------
    // Runs *command* as one unit of work. False when it was refused; the
    // reason is also raised as messageRaised().
    bool execute(std::unique_ptr<ICommand> command);
    bool undo();
    bool redo();
    bool canUndo() const { return commands_->canUndo(); }
    bool canRedo() const { return commands_->canRedo(); }
    std::string undoLabel() const { return commands_->nextUndoLabel(); }
    std::string redoLabel() const { return commands_->nextRedoLabel(); }
    // The selection moved or something else happened: the next mergeable
    // command starts a new undo step.
    void breakMerge() { commands_->breakMerge(); }

    // ---- recalculation ----------------------------------------------------------------
    // Work is waiting for a later time slice.
    bool isRecalculating() const { return coordinator_->hasPending(); }
    // Recomputes every formula and query table now, in slices.
    void recalculateAll();
    // Drops the work that is waiting; a later edit or recalculateAll() picks it up again.
    void cancelRecalculation();
    void setAutoRecalc(bool enabled);
    // How long one unit of work may spend recalculating before the rest moves to slices.
    void setRecalcBudget(std::chrono::milliseconds budget);

    // ---- SQL --------------------------------------------------------------------------
    // Rebuilds the SQL schema when the document's structure changed since the
    // last rebuild (always when *force*): what the workbench lists and queries.
    core::Status refreshSqlSchema(bool force = false);
    // Runs the statement of one query table now and announces its result.
    void refreshQueryTable(core::EntityId queryTableId);

    // ---- media -------------------------------------------------------------------------
    // Stores a picture (or another attachment) with the document: in the file
    // when it has one, otherwise in memory until it gets one. Returns the
    // content hash that names it, or "" when it could not be stored.
    std::string storeMedia(std::string_view mimeType, std::string_view bytes, int width, int height);
    // The bytes stored under a content hash; empty when there are none.
    std::string mediaBytes(std::string_view sha256) const;

    // ---- changes outside commands -----------------------------------------------------
    // The model was changed directly (an import, a script): persists the whole
    // document and tells the views to rebuild everything. The undo stack is
    // cleared — nothing below a change that cannot be undone may be undone.
    void adoptExternalChanges();

    // ---- view state: persisted, never undone ------------------------------------------
    void setActiveSheet(core::EntityId sheetId);
    core::EntityId activeSheet() const { return model_.settings().activeSheetId; }
    void storeSheetView(core::EntityId sheetId, double zoom, double scrollX, double scrollY);

    // ---- tuning -----------------------------------------------------------------------
    formula::EngineSettings& formulaSettings() { return formulas_->settings(); }
    void setSqlTimeoutMs(int milliseconds);

signals:
    // The model is about to be replaced (new, open, reload): drop every item, selection and editor state.
    void documentAboutToBeReplaced();
    void documentReplaced();
    // What one unit of work or time slice changed, the model events in order: repaint what they name.
    void documentChanged(const std::vector<ousia::core::DocumentChangeEvent>& events);
    void undoChanged(bool canUndo, bool canRedo);
    void saveNeededChanged(bool needed);
    // Recalculated cells and query tables of a finished time slice (not of the synchronous part of a unit of work, which documentChanged() covers).
    void recalculationChanged(bool pending);
    // The tables the SQL workbench can query were rebuilt.
    void schemaChanged();
    // Something the user should see: a refused command, a script that did not load.
    void messageRaised(const QString& text);

private:
    // core::DocumentChangeEventSink
    void record(const core::DocumentChangeEvent& event) override;
    // RecalcCoordinator::Listener
    void recalculationDeferred(bool deferred) override;
    void sliceFinished(const formula::RecalcReport& report) override;
    void scriptErrors(const std::vector<std::string>& errors) override;

    core::Status commit(CommandContext& ctx);
    core::Status persistAndAnnounce(std::vector<core::DocumentChangeEvent>& events);
    void announce(std::vector<core::DocumentChangeEvent>& events);
    void finishDocumentLoad();
    // Tells, once, what the migrations did to the file opened: the old
    // format's single-cell formulas became values; its header bands became
    // the one fixed header row of every table.
    void reportConvertedFormulas();
    void onSliceTimer();

    core::DocumentModel model_;
    storage::SqliteDocumentRepository repository_;
    std::unique_ptr<formula::FormulaEngine> formulas_;
    std::unique_ptr<sql::SqlQueryEngine> sql_;
    std::unique_ptr<SqlQueryRunner> runner_;
    std::unique_ptr<RecalcCoordinator> coordinator_;
    CommandContext context_;
    std::unique_ptr<CommandStack> commands_;
    // Where the sink puts the events: those of the unit of work or the slice in progress.
    std::vector<core::DocumentChangeEvent>* sink_ = &sliceEvents_;
    std::vector<core::DocumentChangeEvent> sliceEvents_;
    std::string path_;
    bool dirty_ = false;
    // Fires between frames while work is deferred; onSliceTimer() continues it.
    QTimer* sliceTimer_ = nullptr;
};

} // namespace ousia::app
