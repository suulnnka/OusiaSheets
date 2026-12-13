// The editor that opens inside a cell (doc 02 section 3.4). A frameless text
// edit over the viewport: the controller positions it and decides what a
// commit means.
#include "ui/canvas/InlineCellEditor.h"

#include "ui/Theme.h"

#include <QEvent>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

#include <algorithm>

namespace ousia::ui {

namespace {
// Room for the frame and the text margins around the cell text.
constexpr double kEditorPadding = 6.0;
constexpr double kMinHeight = 20.0;
} // namespace

InlineCellEditor::InlineCellEditor(QWidget* parent)
    : QTextEdit(parent)
{
    setObjectName("inlineCellEditor");
    setFrameShape(QFrame::Box);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setLineWrapMode(QTextEdit::NoWrap);
    setTabChangesFocus(false);
    setStyleSheet(QStringLiteral("QTextEdit { background: rgba(255, 255, 255, 235); border: 1.5px solid %1;"
                                 " border-radius: 2px; color: #1D2433; }")
                      .arg(theme().selectionStroke.name()));
    connect(this, &QTextEdit::textChanged, this, [this] { emit textEdited(toPlainText()); });
}

InlineCellEditor::~InlineCellEditor() = default;

void InlineCellEditor::open(const QRectF& cellRect, const QString& text, double zoom, bool selectAllText)
{
    cellRect_ = cellRect;
    zoom_ = zoom > 0.0 ? zoom : 1.0;
    setPlainText(text);
    QTextCursor cursor = textCursor();
    cursor.movePosition(QTextCursor::End);
    setTextCursor(cursor);
    fitToText();
    show();
    raise();
    setFocus();
    if (selectAllText) {
        QTextEdit::selectAll();
    }
}

void InlineCellEditor::close()
{
    // focusOutEvent fires while hiding; the guard keeps it from committing.
    closing_ = true;
    clearFocus();
    hide();
    closing_ = false;
}

QString InlineCellEditor::text() const
{
    return toPlainText();
}

void InlineCellEditor::setCellRect(const QRectF& cellRect, double zoom)
{
    cellRect_ = cellRect;
    zoom_ = zoom > 0.0 ? zoom : 1.0;
    fitToText();
}

void InlineCellEditor::insertText(const QString& text)
{
    if (!isVisible()) {
        open(cellRect_, {}, zoom_, false);
    }
    textCursor().insertText(text);
    fitToText();
}

void InlineCellEditor::keyPressEvent(QKeyEvent* event)
{
    const bool shift = event->modifiers() & Qt::ShiftModifier;
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        if (event->modifiers() & (Qt::AltModifier | Qt::ControlModifier)) {
            // Alt+Enter: a line break inside the cell (PRD section 4.3).
            textCursor().insertText(QString(QChar::ParagraphSeparator));
            fitToText();
            event->accept();
            return;
        }
        emit committed(toPlainText());
        emit moveRequested(shift ? -1 : 1, 0);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Tab) {
        emit committed(toPlainText());
        emit moveRequested(0, shift ? -1 : 1);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        emit cancelled();
        event->accept();
        return;
    }
    QTextEdit::keyPressEvent(event);
}

void InlineCellEditor::focusOutEvent(QFocusEvent* event)
{
    QTextEdit::focusOutEvent(event);
    if (!closing_ && isVisible() && !toPlainText().isEmpty()) {
        emit committed(toPlainText());
    }
}

void InlineCellEditor::fitToText()
{
    const Theme& t = theme();
    QFont font = t.sans(t.cellFontSize * zoom_);
    setFont(font);
    document()->setDefaultFont(font);

    // Grow to the right, then downwards, when the text does not fit (doc 02
    // section 3.4).
    const QFontMetricsF metrics(font);
    double textWidth = 0.0;
    int lineCount = 0;
    for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
        const double width = block.layout()->lineCount() > 0
            ? static_cast<double>(block.layout()->lineAt(block.layout()->lineCount() - 1).naturalTextWidth())
            : 0.0;
        textWidth = std::max(textWidth, width);
        lineCount += block.layout()->lineCount();
    }
    const double lineHeight = metrics.height();
    const double width = std::max(cellRect_.width(), textWidth + kEditorPadding + 4.0);
    double height = std::max(cellRect_.height(), kMinHeight);
    if (lineCount > 1) {
        height = std::max(height, static_cast<double>(lineCount) * lineHeight + kEditorPadding);
    }
    setGeometry(QRectF(cellRect_.topLeft(), QSizeF(width, height)).toRect());
}

} // namespace ousia::ui
