#pragma once

#include "core/model/Document.h"

#include <QWidget>

#include <vector>

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// The "SQL 查询" tool page (PRD section 7.3, doc 06): the schema of the
// document and its saved queries on the left, an SQL editor in the middle,
// the result set with its row count and running time below. Statements run
// through the session's read-only engine; they never change the document.
class SqlWorkbenchView : public QWidget {
    Q_OBJECT

public:
    explicit SqlWorkbenchView(app::DocumentSession& session, QWidget* parent = nullptr);
    ~SqlWorkbenchView() override;

public slots:
    // The tables or columns of the document changed: rebuild the schema tree.
    void schemaChanged();
    // Saved queries or query tables changed: reload the lists.
    void documentChanged(const std::vector<core::DocumentChangeEvent>& events);

signals:
    // A query table was created on the canvas: show it there.
    void objectRequested(core::EntityId objectId);
    void messageRaised(const QString& text);
};

} // namespace ousia::ui
