#pragma once

#include <QRectF>
#include <QString>
#include <QTextEdit>

namespace ousia::ui {

// The editor that opens inside a cell (doc 02 section 3.4): a frameless text
// edit over the viewport whose font follows the canvas zoom and that grows to
// the right, or downwards, when the text does not fit the cell.
//
// The canvas controller owns it: it opens the editor, moves it while the
// canvas scrolls, and decides what a commit means.
class InlineCellEditor : public QTextEdit {
    Q_OBJECT

public:
    explicit InlineCellEditor(QWidget* parent = nullptr);
    ~InlineCellEditor() override;

    // Opens over *cellRect* (viewport coordinates) showing *text*, scaled by
    // *zoom*; with *selectAll* the text is selected so that typing replaces it.
    void open(const QRectF& cellRect, const QString& text, double zoom, bool selectAll);
    // Hides the editor without emitting anything.
    void close();
    bool isEditing() const { return isVisible(); }

    QString text() const;

    // The cell moved under the viewport (scroll, zoom): follow it.
    void setCellRect(const QRectF& cellRect, double zoom);
    // Text typed or pasted while the editor was not open.
    void insertText(const QString& text);

signals:
    // Enter, Tab, or focus lost: the controller stores the text.
    void committed(const QString& text);
    // Escape: the controller drops the edit.
    void cancelled();
    // The text changed (the controller may grow the editor or switch to the
    // formula editor when the first character is "=").
    void textEdited(const QString& text);
    // The user asked to leave the cell: Tab / Shift+Tab move sideways,
    // Enter / Shift+Enter move down / up.
    void moveRequested(int rowDelta, int colDelta);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    void fitToText();

    QRectF cellRect_;
    double zoom_ = 1.0;
    bool closing_ = false;
};

} // namespace ousia::ui
