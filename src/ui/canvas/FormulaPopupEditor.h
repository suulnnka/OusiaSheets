#pragma once

#include "core/model/Cell.h"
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

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// The floating formula editor (PRD section 6, doc 02 section 3.4): a panel
// with an "fx" mark, a multi-line code area, ✓ and ✕ buttons and a status
// strip. References are shown as coloured pills, the same colour the canvas
// outlines their cells with; a completion list offers the functions and the
// methods of ranges and arrays.
//
// The editor compiles what is typed through the session's formula engine
// without storing anything. The canvas controller opens and positions it,
// forwards the cells the user picks, and stores the source on commit().
class FormulaPopupEditor : public QWidget {
    Q_OBJECT

public:
    explicit FormulaPopupEditor(app::DocumentSession& session, QWidget* parent = nullptr);
    ~FormulaPopupEditor() override;

    // Edits the formula of *cell*. *anchor* is the cell's rectangle on the
    // viewport (the panel is a child of that viewport); the panel opens below
    // the cell, or above it when there is no room.
    // *initial* is the source without the leading "=".
    void open(const core::CellKey& cell, const QRectF& anchor, const QString& initial);
    // Hides the panel without emitting anything.
    void close();
    bool isEditing() const { return isVisible(); }
    core::CellKey cell() const { return cell_; }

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
    // cell. Losing the focus commits nothing — the user may be picking cells.
    void committed(const QString& source);
    // ✕ or Escape.
    void cancelled();
    // The references changed: the canvas outlines them in these colours.
    void referencesChanged(const std::vector<ReferenceHighlight>& highlights);
    // The user clicked a pill: picks on the canvas now replace that reference.
    void referenceActivated(int slot);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    class CodeEdit;
    // One reference as it lies on screen: its rectangle in the code area.
    struct PillRect {
        QRect rect;
        QColor color;
        bool active = false;
    };

    void accept();
    void cancel();
    void onTextChanged();
    void recompile();
    void updatePreview();
    void updateActiveReference();
    void publishHighlights();
    void showCompletion();
    void applyCompletion(int row);
    // The reference under a text position in the code area; -1 for none.
    int referenceAt(int position) const;
    void setActiveSlot(int slot);
    void replaceReference(int slot, const QString& text);
    // Right-clicking a pill asks how to lock its rows and columns.
    void showLockMenu(int slot);
    std::vector<PillRect> pillRectangles() const;

    app::DocumentSession& session_;
    CodeEdit* code_ = nullptr;
    // The "=" before the code, as the formula reads in its cell.
    QLabel* equals_ = nullptr;
    QWidget* header_ = nullptr;
    QLabel* status_ = nullptr;
    // A window of its own, so that it can reach past the panel.
    QListWidget* completion_ = nullptr;
    QTimer* previewTimer_ = nullptr;
    core::CellKey cell_;
    formula::Location where_;
    formula::CompileResult compiled_;
    std::vector<ReferenceHighlight> highlights_;
    std::optional<int> activeReference_;
    std::optional<QPoint> dragOffset_;
    bool opening_ = false;
    double zoom_ = 1.0;
};

} // namespace ousia::ui
