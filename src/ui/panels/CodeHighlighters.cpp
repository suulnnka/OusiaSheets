#include "ui/panels/CodeHighlighters.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QKeyEvent>
#include <QPainter>
#include <QStringListModel>

namespace ousia::ui {

namespace {

// A rule pattern that matches whole words.
QRegularExpression words(const QString& alternatives)
{
    return QRegularExpression(QStringLiteral("\\b(?:%1)\\b").arg(alternatives));
}

QTextCharFormat charFormat(const QColor& color, bool bold)
{
    QTextCharFormat f;
    f.setForeground(color);
    if (bold) {
        f.setFontWeight(QFont::DemiBold);
    }
    return f;
}

constexpr QColor kKeywordColor{0x7B, 0x3F, 0xB5};
constexpr QColor kStringColor{0x2E, 0x7D, 0x32};
constexpr QColor kNumberColor{0xB2, 0x58, 0x1E};
constexpr QColor kCommentColor{0x8A, 0x91, 0x9F};

} // namespace

// ---------------------------------------------------------------------------------------------
// JsHighlighter
// ---------------------------------------------------------------------------------------------

JsHighlighter::JsHighlighter(QTextDocument* document)
    : QSyntaxHighlighter(document)
{
    rules_.push_back({words("function|return|if|else|elif|for|while|do|switch|case|break|continue|try|catch|finally|throw"
                            "|export|import|from|as|default|class|extends|constructor|new|delete|typeof|instanceof|in|of|this|super"
                            "|yield|async|await|static|get|set|var|let|const|void|with|debugger"),
        kKeywordColor, true});
    rules_.push_back({words("true|false|null|undefined|NaN|Infinity"), QColor(0x1E, 0x62, 0xD0), true});
    rules_.push_back({QRegularExpression("\"[^\"\\n]*\"|'[^'\\n]*'|`[^`\\n]*`"), kStringColor, false});
    rules_.push_back({QRegularExpression("\\b0[xX][0-9a-fA-F]+\\b|\\b\\d+(?:\\.\\d+)?(?:[eE][+-]?\\d+)?\\b"), kNumberColor, false});
    rules_.push_back({QRegularExpression("//[^\n]*"), kCommentColor, false});
    blockCommentBegin_ = QRegularExpression("/\\*");
    blockCommentEnd_ = QRegularExpression("\\*/");
}

void JsHighlighter::highlightBlock(const QString& text)
{
    for (const Rule& rule : rules_) {
        auto it = rule.pattern.globalMatch(text);
        while (it.hasNext()) {
            const auto match = it.next();
            setFormat(match.capturedStart(), match.capturedLength(), charFormat(rule.color, rule.bold));
        }
    }

    // Block comments span several blocks; the state carries whether the
    // comment continues into the next block.
    setCurrentBlockState(0);
    bool inComment = previousBlockState() != 0;
    int pos = 0;
    while (pos < text.length()) {
        if (inComment) {
            const auto end = blockCommentEnd_.match(text, pos);
            const int stop = end.hasMatch() ? end.capturedStart() + end.capturedLength() : text.length();
            setFormat(pos, stop - pos, charFormat(kCommentColor, false));
            pos = stop;
            inComment = false;
        } else {
            const auto begin = blockCommentBegin_.match(text, pos);
            if (!begin.hasMatch()) {
                break;
            }
            setFormat(begin.capturedStart(), text.length() - begin.capturedStart(), charFormat(kCommentColor, false));
            pos = begin.capturedStart() + begin.capturedLength();
            inComment = true;
        }
    }
    setCurrentBlockState(inComment ? 1 : 0);
}

// ---------------------------------------------------------------------------------------------
// SqlHighlighter
// ---------------------------------------------------------------------------------------------

SqlHighlighter::SqlHighlighter(QTextDocument* document)
    : QSyntaxHighlighter(document)
{
    rules_.push_back({words("SELECT|FROM|WHERE|GROUP|BY|ORDER|HAVING|LIMIT|OFFSET|WITH|AS|JOIN|LEFT|RIGHT|FULL|INNER|OUTER|CROSS|ON"
                            "|AND|OR|NOT|NULL|IS|IN|BETWEEN|LIKE|GLOB|EXISTS|CASE|WHEN|THEN|ELSE|END|UNION|ALL|DISTINCT"
                            "|INSERT|UPDATE|DELETE|CREATE|DROP|ALTER|VALUES|SET|ASC|DESC"),
        kKeywordColor, true});
    rules_.push_back({words("SUM|COUNT|AVG|MIN|MAX|TOTAL|ROUND|ABS|COALESCE|IFNULL|LENGTH|UPPER|LOWER|SUBSTR|REPLACE|CAST"
                            "|GROUP_CONCAT|strftime|date|datetime|julianday"),
        QColor(0x1E, 0x62, 0xD0), false});
    rules_.push_back({QRegularExpression("'[^'\n]*'"), kStringColor, false});
    rules_.push_back({QRegularExpression("\\b0[xX][0-9a-fA-F]+\\b|\\b\\d+(?:\\.\\d+)?(?:[eE][+-]?\\d+)?\\b"), kNumberColor, false});
    rules_.push_back({QRegularExpression("--[^\n]*"), kCommentColor, false});
}

void SqlHighlighter::highlightBlock(const QString& text)
{
    for (const Rule& rule : rules_) {
        auto it = rule.pattern.globalMatch(text);
        while (it.hasNext()) {
            const auto match = it.next();
            setFormat(match.capturedStart(), match.capturedLength(), charFormat(rule.color, rule.bold));
        }
    }
}

// ---------------------------------------------------------------------------------------------
// CompletableTextEdit
// ---------------------------------------------------------------------------------------------

CompletableTextEdit::CompletableTextEdit(QWidget* parent)
    : QPlainTextEdit(parent)
{
}

void CompletableTextEdit::setWords(const QStringList& wordsList)
{
    if (completer_ == nullptr) {
        auto* built = new QCompleter(this);
        built->setWidget(this);
        built->setCompletionMode(QCompleter::PopupCompletion);
        built->setCaseSensitivity(Qt::CaseInsensitive);
        built->setModelSorting(QCompleter::CaseSensitivelySortedModel);
        built->setModel(new QStringListModel(built));
        connect(built, qOverload<const QString&>(&QCompleter::activated), this, [this](const QString& text) {
            // Replace the partial word with the whole completion.
            const QString prefix = completer_->completionPrefix();
            QTextCursor cursor = textCursor();
            cursor.movePosition(QTextCursor::Left, QTextCursor::KeepAnchor, static_cast<int>(prefix.size()));
            cursor.insertText(text);
            setTextCursor(cursor);
        });
        completer_ = built;
    }
    auto* model = qobject_cast<QStringListModel*>(completer_->model());
    if (model != nullptr) {
        model->setStringList(wordsList);
    }
}

void CompletableTextEdit::setCompleter(QCompleter* completer)
{
    completer_ = completer;
    if (completer_ != nullptr) {
        completer_->setWidget(this);
    }
}

void CompletableTextEdit::focusInEvent(QFocusEvent* event)
{
    if (completer_ != nullptr) {
        completer_->setWidget(this);
    }
    QPlainTextEdit::focusInEvent(event);
}

void CompletableTextEdit::keyPressEvent(QKeyEvent* event)
{
    if (completer_ != nullptr && completer_->popup() != nullptr && completer_->popup()->isVisible()) {
        switch (event->key()) {
        case Qt::Key_Enter:
        case Qt::Key_Return:
        case Qt::Key_Escape:
        case Qt::Key_Tab:
        case Qt::Key_Backtab:
            event->ignore();
            return;
        default:
            break;
        }
    }
    QPlainTextEdit::keyPressEvent(event);

    const QString prefix = wordUnderCursor();
    const bool isIdentifierChar = !prefix.isEmpty() && (prefix.back().isLetterOrNumber() || prefix == QLatin1Char('_'));
    if (isIdentifierChar) {
        showCompletions(prefix);
    } else if (completer_ != nullptr) {
        completer_->popup()->hide();
    }
}

void CompletableTextEdit::insertSqlName(const QString& name)
{
    QTextCursor cursor = textCursor();
    if (!cursor.atBlockStart() && !cursor.selectedText().isEmpty()) {
        cursor.removeSelectedText();
    }
    cursor.insertText(name);
    setTextCursor(cursor);
}

QString CompletableTextEdit::wordUnderCursor()
{
    QTextCursor cursor = textCursor();
    cursor.select(QTextCursor::WordUnderCursor);
    return cursor.selectedText();
}

void CompletableTextEdit::showCompletions(const QString& prefix)
{
    if (completer_ == nullptr) {
        return;
    }
    completer_->setCompletionPrefix(prefix);
    if (completer_->completionCount() == 0) {
        completer_->popup()->hide();
        return;
    }
    // Show the popup under the caret.
    QRect rect = cursorRect();
    rect.setWidth(completer_->popup()->sizeHintForColumn(0) + 20);
    completer_->complete(rect);
    completer_->popup()->setCurrentIndex(completer_->completionModel()->index(0, 0));
}

} // namespace ousia::ui
