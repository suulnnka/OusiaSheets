#pragma once

#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QSyntaxHighlighter>
#include <QVector>

class QCompleter;

namespace ousia::ui {

// Light-weight JavaScript highlighting for the script library's editor:
// keywords, strings, numbers and comments (// and /* */).
class JsHighlighter : public QSyntaxHighlighter {
    Q_OBJECT

public:
    explicit JsHighlighter(QTextDocument* document);

protected:
    void highlightBlock(const QString& text) override;

private:
    struct Rule {
        QRegularExpression pattern;
        QColor color;
        bool bold = false;
    };
    QVector<Rule> rules_;
    QRegularExpression blockCommentBegin_;
    QRegularExpression blockCommentEnd_;
};

// The same for SQL: keywords, functions, strings, identifiers, numbers, -- and /* */ comments.
class SqlHighlighter : public QSyntaxHighlighter {
    Q_OBJECT

public:
    explicit SqlHighlighter(QTextDocument* document);

protected:
    void highlightBlock(const QString& text) override;

private:
    struct Rule {
        QRegularExpression pattern;
        QColor color;
        bool bold = false;
    };
    QVector<Rule> rules_;
    QRegularExpression blockCommentBegin_;
    QRegularExpression blockCommentEnd_;
};

// A QPlainTextEdit with word completion: the SQL editor offers table and
// column names while the user types an identifier.
class CompletableTextEdit : public QPlainTextEdit {
    Q_OBJECT

public:
    explicit CompletableTextEdit(QWidget* parent = nullptr);

    void setWords(const QStringList& words);
    void setCompleter(QCompleter* completer);
    QCompleter* completer() const { return completer_; }
    // Inserts a schema name (a table or a column) at the caret, as the
    // schema tree's double click does.
    void insertSqlName(const QString& name);

signals:
    void executeRequested();

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;

private:
    // The word under the cursor; empty between identifiers.
    QString wordUnderCursor();
    void showCompletions(const QString& prefix);

    QCompleter* completer_ = nullptr;
};

} // namespace ousia::ui
