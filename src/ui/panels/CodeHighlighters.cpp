#include "ui/panels/CodeHighlighters.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QKeyEvent>
#include <QPainter>
#include <QStringListModel>

#include <algorithm>
#include <vector>

namespace ousia::ui {

namespace {

// A rule pattern that matches whole words (case-insensitive for SQL keywords).
QRegularExpression words(const QString& alternatives, bool caseInsensitive = false)
{
    QRegularExpression re(QStringLiteral("\\b(?:%1)\\b").arg(alternatives));
    if (caseInsensitive) {
        re.setPatternOptions(QRegularExpression::CaseInsensitiveOption);
    }
    return re;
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

constexpr QColor kKeywordColor{0x7C, 0x3A, 0xED};
constexpr QColor kBuiltinColor{0x25, 0x63, 0xEB};
constexpr QColor kStringColor{0x15, 0x80, 0x3D};
constexpr QColor kIdentifierColor{0x0F, 0x76, 0x6E};
constexpr QColor kNumberColor{0xC2, 0x41, 0x0C};
constexpr QColor kCommentColor{0x94, 0xA3, 0xB8};

} // namespace

// ---------------------------------------------------------------------------------------------
// JsHighlighter
// ---------------------------------------------------------------------------------------------

JsHighlighter::JsHighlighter(QTextDocument* document)
    : QSyntaxHighlighter(document)
{
    // Ordered so strings and line comments claim spans before keywords/numbers.
    rules_.push_back({QRegularExpression("//[^\\n]*"), kCommentColor, false});
    rules_.push_back({QRegularExpression("\"(?:\\\\.|[^\"\\\\\\n])*\"|'(?:\\\\.|[^'\\\\\\n])*'|`(?:\\\\.|[^`\\\\])*`"),
        kStringColor, false});
    rules_.push_back({words("function|return|if|else|for|while|do|switch|case|break|continue|try|catch|finally|throw"
                            "|export|import|from|as|default|class|extends|constructor|new|delete|typeof|instanceof|in|of|this|super"
                            "|yield|async|await|static|get|set|var|let|const|void|with|debugger"),
        kKeywordColor, true});
    rules_.push_back({words("true|false|null|undefined|NaN|Infinity"), kBuiltinColor, true});
    rules_.push_back({QRegularExpression("\\b0[xX][0-9a-fA-F]+\\b|\\b\\d+(?:\\.\\d+)?(?:[eE][+-]?\\d+)?\\b"), kNumberColor, false});
    blockCommentBegin_ = QRegularExpression("/\\*");
    blockCommentEnd_ = QRegularExpression("\\*/");
}

void JsHighlighter::highlightBlock(const QString& text)
{
    std::vector<bool> taken(static_cast<std::size_t>(text.size()), false);
    const auto free = [&taken](int start, int length) {
        return std::none_of(taken.begin() + start, taken.begin() + start + length, [](bool used) { return used; });
    };
    const auto claim = [&taken](int start, int length) {
        std::fill(taken.begin() + start, taken.begin() + start + length, true);
    };

    // Block comments span multiple blocks and override everything inside them.
    setCurrentBlockState(0);
    bool inComment = previousBlockState() != 0;
    int pos = 0;
    while (pos < text.length()) {
        if (inComment) {
            const auto end = blockCommentEnd_.match(text, pos);
            const int stop = end.hasMatch() ? end.capturedStart() + end.capturedLength() : text.length();
            claim(pos, stop - pos);
            setFormat(pos, stop - pos, charFormat(kCommentColor, false));
            pos = stop;
            inComment = false;
        } else {
            const auto begin = blockCommentBegin_.match(text, pos);
            if (!begin.hasMatch()) {
                break;
            }
            const int start = begin.capturedStart();
            const auto end = blockCommentEnd_.match(text, start + begin.capturedLength());
            const int stop = end.hasMatch() ? end.capturedStart() + end.capturedLength() : text.length();
            claim(start, stop - start);
            setFormat(start, stop - start, charFormat(kCommentColor, false));
            pos = stop;
            inComment = !end.hasMatch();
        }
    }
    setCurrentBlockState(inComment ? 1 : 0);

    for (const Rule& rule : rules_) {
        auto it = rule.pattern.globalMatch(text);
        while (it.hasNext()) {
            const auto match = it.next();
            const int start = match.capturedStart();
            const int length = match.capturedLength();
            if (free(start, length)) {
                claim(start, length);
                setFormat(start, length, charFormat(rule.color, rule.bold));
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------
// SqlHighlighter
// ---------------------------------------------------------------------------------------------

SqlHighlighter::SqlHighlighter(QTextDocument* document)
    : QSyntaxHighlighter(document)
{
    // Comments, strings, and quoted identifiers claim spans before keywords.
    rules_.push_back({QRegularExpression("--[^\\n]*"), kCommentColor, false});
    rules_.push_back({QRegularExpression("'(?:''|[^'\\n])*'"), kStringColor, false});
    rules_.push_back({QRegularExpression("\"(?:\"\"|[^\"\\n])*\""), kIdentifierColor, false});
    rules_.push_back({words("SELECT|FROM|WHERE|GROUP|BY|ORDER|HAVING|LIMIT|OFFSET|WITH|AS|JOIN|LEFT|RIGHT|FULL|INNER|OUTER|CROSS|ON"
                            "|AND|OR|NOT|NULL|IS|IN|BETWEEN|LIKE|GLOB|EXISTS|CASE|WHEN|THEN|ELSE|END|UNION|ALL|DISTINCT"
                            "|INSERT|UPDATE|DELETE|CREATE|DROP|ALTER|VALUES|SET|ASC|DESC|OVER|PARTITION|WINDOW", true),
        kKeywordColor, true});
    rules_.push_back({words("SUM|COUNT|AVG|MIN|MAX|TOTAL|ROUND|ABS|COALESCE|IFNULL|LENGTH|UPPER|LOWER|SUBSTR|REPLACE|CAST"
                            "|GROUP_CONCAT|strftime|date|datetime|julianday|row_number|rank|dense_rank|lag|lead", true),
        kBuiltinColor, false});
    rules_.push_back({QRegularExpression("\\b0[xX][0-9a-fA-F]+\\b|\\b\\d+(?:\\.\\d+)?(?:[eE][+-]?\\d+)?\\b"), kNumberColor, false});
    blockCommentBegin_ = QRegularExpression("/\\*");
    blockCommentEnd_ = QRegularExpression("\\*/");
}

void SqlHighlighter::highlightBlock(const QString& text)
{
    std::vector<bool> taken(static_cast<std::size_t>(text.size()), false);
    const auto free = [&taken](int start, int length) {
        return std::none_of(taken.begin() + start, taken.begin() + start + length, [](bool used) { return used; });
    };
    const auto claim = [&taken](int start, int length) {
        std::fill(taken.begin() + start, taken.begin() + start + length, true);
    };

    setCurrentBlockState(0);
    bool inComment = previousBlockState() != 0;
    int pos = 0;
    while (pos < text.length()) {
        if (inComment) {
            const auto end = blockCommentEnd_.match(text, pos);
            const int stop = end.hasMatch() ? end.capturedStart() + end.capturedLength() : text.length();
            claim(pos, stop - pos);
            setFormat(pos, stop - pos, charFormat(kCommentColor, false));
            pos = stop;
            inComment = false;
        } else {
            const auto begin = blockCommentBegin_.match(text, pos);
            if (!begin.hasMatch()) {
                break;
            }
            const int start = begin.capturedStart();
            const auto end = blockCommentEnd_.match(text, start + begin.capturedLength());
            const int stop = end.hasMatch() ? end.capturedStart() + end.capturedLength() : text.length();
            claim(start, stop - start);
            setFormat(start, stop - start, charFormat(kCommentColor, false));
            pos = stop;
            inComment = !end.hasMatch();
        }
    }
    setCurrentBlockState(inComment ? 1 : 0);

    for (const Rule& rule : rules_) {
        auto it = rule.pattern.globalMatch(text);
        while (it.hasNext()) {
            const auto match = it.next();
            const int start = match.capturedStart();
            const int length = match.capturedLength();
            if (free(start, length)) {
                claim(start, length);
                setFormat(start, length, charFormat(rule.color, rule.bold));
            }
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
    if ((event->modifiers() & Qt::ControlModifier) != 0
        && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)) {
        if (completer_ != nullptr && completer_->popup() != nullptr) {
            completer_->popup()->hide();
        }
        emit executeRequested();
        event->accept();
        return;
    }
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
