#pragma once

#include "core/model/Document.h"
#include "formula/transpiler/FormulaCompiler.h"
#include "ui/Selection.h"

#include <QLabel>
#include <QListWidget>
#include <QPoint>
#include <QRectF>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <optional>
#include <vector>

class QToolButton;

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// The floating column formula editor (doc 01 section 6, doc 02 section 3.4):
// a panel with an "fx" mark and the name of the column being edited, a
// multi-line code area, ✓ and ✕ buttons, "清除公式" and a status strip.
// References are shown as coloured pills, the same colour the canvas outlines
// their cells with; a completion list offers the columns of the table, the
// functions and the methods of ranges and arrays. The status strip shows what
// the formula computes for one data row.
//
// The editor compiles what is typed through the session's formula engine
// without storing anything. The canvas controller opens and positions it,
// forwards the columns and cells the user picks, and stores the source of the
// column on commit().
class FormulaPopupEditor : public QWidget {
    Q_OBJECT

public:
    explicit FormulaPopupEditor(app::DocumentSession& session, QWidget* parent = nullptr);
    ~FormulaPopupEditor() override;

    // Edits the formula of the column *column*. *anchor* is a rectangle of the
    // viewport to open at (the panel is a child of that viewport): the fx
    // badge of the column, or the cell the user typed in. The panel opens
    // below it, or above it when there is no room. *previewRow* is the data
    // row the status strip computes for (the first one when it is none), and
    // *initial* the source without the leading "=".
    void open(const core::ColumnKey& column, int previewRow, const QRectF& anchor, const QString& initial);
    // Hides the panel without emitting anything.
    void close();
    bool isEditing() const { return isVisible(); }
    core::ColumnKey column() const { return column_; }
    // The column, and the data row the preview computes for.
    formula::Location where() const { return where_; }
    // The data row the preview computes for; the first one when *rowPos* is
    // not a data row.
    void setPreviewRow(int rowPos);

    // The source without the leading "=".
    QString source() const;
    // Typed characters or pasted text at the caret.
    void insertText(const QString& text);
    // A reference picked on the canvas: replaces the reference whose pill is
    // active, else goes in at the caret. Returns the slot the reference has
    // in the compiled formula (-1 when it does not compile).
    int insertReference(const QString& referenceText);
    // The reference whose pill has the caret, or was last clicked.
    std::optional<int> activeReference() const;

    // Scales the text with the canvas zoom.
    void setZoom(double zoom);

public slots:
    void moveAbove(const QRectF& anchor);

signals:
    // ✓ or Enter (without Shift): the controller stores the source in the
    // column. Losing the focus commits nothing — the user may be picking
    // cells.
    void committed(const QString& source);
    // "清除公式": the controller turns the column back into a data column.
    void cleared();
    // ✕ or Escape.
    void cancelled();
    // The references changed: the canvas outlines them in these colours.
    void referencesChanged(const std::vector<ReferenceHighlight>& highlights);
    // The user clicked a pill: picks on the canvas now replace that reference.
    void referenceActivated(int slot);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    class CodeEdit;
    // One line of a reference as it lies on screen: its rectangle in the code
    // area, and whether the arrow that opens its menu is in it.
    struct PillRect {
        QRect rect;
        QColor color;
        int slot = -1;
        bool active = false;
        // A relative column and a single named cell have a menu: the row
        // offsets, or the whole column.
        bool menu = false;
        bool arrowHere = false;
    };

    void accept();
    void cancel();
    void clear();
    void setExpanded(bool expanded);
    void onTextChanged();
    void recompile();
    void updatePreview();
    void updateActiveReference();
    void publishHighlights();
    void showCompletion();
    void applyCompletion(int row);
    // The reference under a text position in the code area; -1 for none.
    int referenceAt(int position) const;
    // The reference whose menu arrow lies under *point*; -1 for none.
    int pillMenuAt(const QPoint& point) const;
    void setActiveSlot(int slot);
    void replaceReference(int slot, const QString& text);
    // The menu of a pill: the row offsets of a relative column, or the whole
    // column instead of one value of it.
    void showPillMenu(int slot);
    std::vector<PillRect> pillRectangles() const;
    // The names the header shows the column by: its letter and its title.
    QString columnTitleLabel() const;

    app::DocumentSession& session_;
    CodeEdit* code_ = nullptr;
    // The "=" before the code, as the formula reads in a cell.
    QLabel* equals_ = nullptr;
    QWidget* header_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* status_ = nullptr;
    QToolButton* clearButton_ = nullptr;
    QToolButton* toggleButton_ = nullptr;
    // A window of its own, so that it can reach past the panel.
    QListWidget* completion_ = nullptr;
    QTimer* previewTimer_ = nullptr;
    core::ColumnKey column_;
    formula::Location where_;
    formula::CompileResult compiled_;
    std::vector<ReferenceHighlight> highlights_;
    std::optional<int> activeReference_;
    std::optional<QPoint> dragOffset_;
    bool opening_ = false;
    bool expanded_ = false;
    double zoom_ = 1.0;
};

} // namespace ousia::ui
