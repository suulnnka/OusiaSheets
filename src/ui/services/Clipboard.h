#pragma once

#include "core/model/Document.h"
#include "ui/Selection.h"

#include <QObject>

#include <string>
#include <string_view>
#include <vector>

class QClipboard;

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// Copy and paste between cells, objects and other programs (PRD section 4.3).
// Everything goes through commands, so a paste can be undone.
//
// The formats on the system clipboard:
//   application/x-ousia-cells   internal JSON: values, style and format
//                               content (not ids), cell by cell; whole columns
//                               bring their column formulas along
//   application/x-ousia-objects internal JSON: whole objects as the storage
//                               layer's JSON describes them
//   text/plain                  TSV of what the cells display
//   text/html                   the same as an HTML table
class ClipboardService : public QObject {
    Q_OBJECT

public:
    enum class Action { Copy, Cut };

    ClipboardService(app::DocumentSession& session, QClipboard* clipboard, QObject* parent = nullptr);

    // Cells of a table. Cut empties values; styles stay, and so does what the
    // data rows of a formula column compute.
    bool copyCells(core::EntityId tableId, const CellRange& range, Action action);
    // Pastes the clipboard into the table with its top-left cell at *row*,
    // *col*: OusiaSheets cells, a rectangular text (TSV, or one field per
    // line), or anything else as the text of the one cell. Text is pasted as
    // values; OusiaSheets cells copied as whole columns also give the target
    // columns their column formulas (or take them away).
    bool pasteCells(core::EntityId tableId, int row, int col);
    static bool hasCells(const QClipboard* clipboard);

    // Whole objects of one sheet (tables with their cells, charts, text
    // boxes, shapes, pictures). Cut removes them.
    bool copyObjects(const std::vector<core::EntityId>& objectIds, Action action);
    // Puts copies on *sheetId*, *offsetX* / *offsetY* pixels away from where
    // the originals were; tables get free names.
    bool pasteObjects(core::EntityId sheetId, double offsetX, double offsetY);
    static bool hasObjects(const QClipboard* clipboard);

    // Text split into rows (lines) and fields (tabs); "\r\n" and "\n" both
    // end a row, quotes are taken literally.
    static std::vector<std::vector<std::string>> tableFromText(std::string_view text);

signals:
    void failed(const QString& message);
};

} // namespace ousia::ui
