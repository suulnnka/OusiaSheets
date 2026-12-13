#pragma once

#include "core/model/Document.h"

#include <QWidget>

#include <vector>

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// The "JS 函数库" tool page (PRD section 6, doc 04 section 7.2): the modules
// of the document, a code editor, a test pad, and the formulas that depend on
// the selected function.
class ScriptLibraryView : public QWidget {
    Q_OBJECT

public:
    explicit ScriptLibraryView(app::DocumentSession& session, QWidget* parent = nullptr);
    ~ScriptLibraryView() override;

public slots:
    // Scripts changed elsewhere (undo, open): reload the module list, keeping
    // the edited module selected when it still exists.
    void documentChanged(const std::vector<core::DocumentChangeEvent>& events);

signals:
    // The user picked a dependent formula: the canvas selects that cell.
    void cellRequested(core::EntityId tableId, int row, int col);
    void messageRaised(const QString& text);
};

} // namespace ousia::ui
