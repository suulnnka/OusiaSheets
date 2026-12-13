#include "ui/canvas/FormulaPopupEditor.h"

#include "app/DocumentSession.h"
#include "core/value/ValueFormatter.h"
#include "formula/FormulaEngine.h"
#include "ui/Theme.h"

#include <QCursor>
#include <QEvent>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QSet>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <iterator>
#include <utility>

namespace ousia::ui {

namespace {

// How long after the last keystroke the preview is computed.
constexpr int kPreviewDelayMs = 160;
constexpr int kMinWidth = 520;
constexpr int kPanelHeight = 176;
constexpr int kCompletionRows = 9;
constexpr int kCompletionRowHeight = 28;

// What "." offers in a formula: the methods of ranges and arrays.
const char* const kRangeMethods[]{
    "filter", "map", "reduce", "flat", "find", "findIndex", "findLast", "some", "every", "forEach", "at", "slice",
    "includes", "indexOf", "join", "sort", "reverse", "concat", "keys", "entries", "toArray", "rows", "cols", "cell",
    "nums", "sum", "avg", "average", "min", "max", "median", "count", "countNums", "countA", "unique", "compact",
    "first", "last", "length", "rowCount", "colCount",
};

const char* const kKeywords[]{
    "const", "let", "var", "function", "return", "if", "else", "for", "while", "do", "switch", "case", "break",
    "continue", "new", "typeof", "instanceof", "in", "of", "try", "catch", "finally", "throw", "true", "false",
    "null", "undefined", "class", "extends", "async", "await", "yield", "delete", "void", "this",
};

const char* const kFunctionKind = "[函数]";
const char* const kMethodKind = "[方法]";
const char* const kTableKind = "[表格]";

// The word being typed, at the end of a line.
const QRegularExpression& trailingWord()
{
    static const QRegularExpression pattern("(?:[A-Za-z_$][A-Za-z0-9_$]*)$");
    return pattern;
}

// Byte offset in the UTF-8 source -> position in the QString that is shown.
int textPositionOf(const QString& text, std::size_t byteOffset)
{
    std::size_t bytes = 0;
    for (int i = 0; i < text.size(); ++i) {
        if (bytes >= byteOffset) {
            return i;
        }
        const char32_t unit = text.at(i).unicode();
        if (text.at(i).isHighSurrogate() && i + 1 < text.size()) {
            bytes += 4; // the loop steps over the low surrogate too
            ++i;
        } else if (unit < 0x80) {
            bytes += 1;
        } else if (unit < 0x800) {
            bytes += 2;
        } else {
            bytes += 3;
        }
    }
    return text.size();
}

// The reference colour of a slot: pills here, outlines on the canvas.
QColor referenceColor(int slot)
{
    const QVector<QColor>& colors = theme().referenceColors;
    return colors[static_cast<std::size_t>(slot) % static_cast<std::size_t>(colors.size())];
}

} // namespace

// ---------------------------------------------------------------------------------------------
// syntax colouring
// ---------------------------------------------------------------------------------------------

namespace {

// A light JavaScript colouring: comments, strings, numbers, keywords and the
// functions a formula can call. References get their pill from the editor.
class FormulaHighlighter : public QSyntaxHighlighter {
public:
    FormulaHighlighter(QTextDocument* document, QTextEdit* editor)
        : QSyntaxHighlighter(document)
        , editor_(editor)
    {
        keywordFormat.setForeground(QColor("#8E5CE6"));
        keywordFormat.setFontWeight(QFont::Bold);
        stringFormat.setForeground(QColor("#22A06B"));
        numberFormat.setForeground(QColor("#D9538C"));
        functionFormat.setForeground(QColor("#2F7CF6"));
        commentFormat.setForeground(QColor("#9AA3B2"));
        commentFormat.setFontItalic(true);
    }

    void setFunctions(const std::vector<std::string>& names)
    {
        functions_.clear();
        for (const std::string& name : names) {
            functions_.insert(QString::fromStdString(name));
        }
        rehighlight();
    }

protected:
    void highlightBlock(const QString& text) override
    {
        // The size follows the canvas zoom; the colours below stay.
        setFormat(0, text.size(), editor_->font());
        std::vector<bool> taken(static_cast<std::size_t>(text.size()), false);
        const auto free = [&taken](int start, int length) {
            return std::none_of(taken.begin() + start, taken.begin() + start + length, [](bool flag) { return flag; });
        };
        const auto take = [&taken](int start, int length) { std::fill(taken.begin() + start, taken.begin() + start + length, true); };
        const auto paint = [&](const QRegularExpression& pattern, const QTextCharFormat& format) {
            auto matches = pattern.globalMatch(text);
            while (matches.hasNext()) {
                const auto match = matches.next();
                const int start = match.capturedStart();
                const int length = match.capturedLength();
                if (free(start, length)) {
                    take(start, length);
                    setFormat(start, length, format);
                }
            }
        };
        static const QRegularExpression blockComment("/\\*.*?\\*/");
        static const QRegularExpression comment("//[^\\n]*");
        static const QRegularExpression string("\"(?:\\\\.|[^\"\\\\\n])*\"|'(?:\\\\.|[^'\\\\\n])*'|`(?:\\\\.|[^`\\\\])*`");
        static const QRegularExpression number("\\b\\d+(?:\\.\\d+)?(?:[eE][+-]?\\d+)?\\b|\\b0[xX][0-9a-fA-F]+\\b");
        static const QRegularExpression identifier("[A-Za-z_$][A-Za-z0-9_$]*");
        static const QRegularExpression call("\\s*\\(");
        paint(blockComment, commentFormat);
        paint(comment, commentFormat);
        paint(string, stringFormat);
        paint(number, numberFormat);
        auto matches = identifier.globalMatch(text);
        while (matches.hasNext()) {
            const auto match = matches.next();
            const int start = match.capturedStart();
            const int length = match.capturedLength();
            if (!free(start, length)) {
                continue;
            }
            const QString word = match.captured();
            const bool keyword = std::find_if(std::begin(kKeywords), std::end(kKeywords),
                [&word](const char* name) { return word == QLatin1String(name); }) != std::end(kKeywords);
            // A name followed by "(" is a call; the built-ins are upper case.
            const bool isCall = call.match(text, start + length).capturedStart() == start + length;
            take(start, length);
            if (keyword) {
                setFormat(start, length, keywordFormat);
            } else if (isCall && (functions_.contains(word) || word.front().isUpper())) {
                setFormat(start, length, functionFormat);
            }
        }
    }

private:
    QTextEdit* editor_ = nullptr;
    QTextCharFormat keywordFormat;
    QTextCharFormat stringFormat;
    QTextCharFormat numberFormat;
    QTextCharFormat functionFormat;
    QTextCharFormat commentFormat;
    QSet<QString> functions_;
};

} // namespace

// ---------------------------------------------------------------------------------------------
// the code area
// ---------------------------------------------------------------------------------------------

class FormulaPopupEditor::CodeEdit : public QTextEdit {
public:
    CodeEdit(FormulaPopupEditor* owner, QWidget* parent)
        : QTextEdit(parent)
        , owner_(owner)
        , highlighter_(std::make_unique<FormulaHighlighter>(document(), this))
    {
        setObjectName("formulaCode");
        setAcceptRichText(false);
        setFrameShape(QFrame::NoFrame);
        setLineWrapMode(QTextEdit::NoWrap);
        setTabChangesFocus(false);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    void setFunctions(const std::vector<std::string>& names) { highlighter_->setFunctions(names); }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QTextEdit::paintEvent(event);

        // The pills: a translucent rounded film in the reference's colour
        // over its text, so the text stays readable and canvas and editor
        // agree on the colour.
        const std::vector<PillRect> pills = owner_->pillRectangles();
        if (pills.empty()) {
            return;
        }
        QPainter painter(viewport());
        painter.setRenderHint(QPainter::Antialiasing);
        for (const PillRect& pill : pills) {
            QColor fill = pill.color;
            fill.setAlpha(pill.active ? 72 : 42);
            QColor line = pill.color;
            line.setAlpha(pill.active ? 220 : 110);
            painter.setPen(QPen(line, pill.active ? 2.0 : 1.0));
            painter.setBrush(fill);
            painter.drawRoundedRect(pill.rect.adjusted(-3, 1, 3, -1), 5, 5);
        }
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        QListWidget* completion = owner_->completion_;
        if (completion->isVisible()) {
            const int rows = std::max(1, completion->count());
            switch (event->key()) {
            case Qt::Key_Down:
                completion->setCurrentRow((completion->currentRow() + 1) % rows);
                return;
            case Qt::Key_Up:
                completion->setCurrentRow((completion->currentRow() - 1 + rows) % rows);
                return;
            case Qt::Key_Enter:
            case Qt::Key_Return:
            case Qt::Key_Tab:
                owner_->applyCompletion(completion->currentRow());
                return;
            case Qt::Key_Escape:
                completion->hide();
                return;
            default:
                break;
            }
        }
        switch (event->key()) {
        case Qt::Key_Escape:
            owner_->cancel();
            return;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            if ((event->modifiers() & Qt::ShiftModifier) == 0) {
                owner_->accept();
                return;
            }
            break; // Shift+Enter: a new line in a long formula
        case Qt::Key_Tab:
            insertPlainText("  ");
            return;
        default:
            break;
        }
        QTextEdit::keyPressEvent(event);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        const int slot = owner_->referenceAt(cursorForPosition(event->pos()).position());
        QTextEdit::mousePressEvent(event);
        if (slot >= 0) {
            // A click on a pill: the next pick on the canvas replaces it.
            // The right button asks how to lock it.
            owner_->setActiveSlot(slot);
            if (event->button() == Qt::RightButton) {
                owner_->showLockMenu(slot);
            }
        }
    }

private:
    FormulaPopupEditor* owner_;
    std::unique_ptr<FormulaHighlighter> highlighter_;
};

// ---------------------------------------------------------------------------------------------
// FormulaPopupEditor
// ---------------------------------------------------------------------------------------------

FormulaPopupEditor::FormulaPopupEditor(app::DocumentSession& session, QWidget* parent)
    : QWidget(parent)
    , session_(session)
{
    setObjectName("formulaEditor");
    setVisible(false);
    setAttribute(Qt::WA_StyledBackground, true);
    setStyleSheet(
        "FormulaPopupEditor { background: #FFFFFF; border: 1px solid #D5DAE1; border-radius: 10px; }"
        "#formulaHeader { background: #F7F8FA; border-bottom: 1px solid #E6E9EF;"
        " border-top-left-radius: 10px; border-top-right-radius: 10px; }"
        "#formulaMark { color: #2F7CF6; background: #E4ECFB; border-radius: 9px; padding: 1px 8px; font-style: italic; }"
        "#formulaCode { background: #FFFFFF; border: none; }"
        "#formulaStatus { color: #6B7280; border-top: 1px solid #EFF1F4; padding: 3px 10px; }"
        "#formulaAccept { background: #34C759; color: #FFFFFF; border: none; border-radius: 10px; width: 20px; height: 20px;"
        " font-weight: bold; }"
        "#formulaCancel { background: #FF3B30; color: #FFFFFF; border: none; border-radius: 10px; width: 20px; height: 20px;"
        " font-weight: bold; }");
    auto* shadow = new QGraphicsDropShadowEffect(this);
    shadow->setBlurRadius(static_cast<int>(theme().cardShadowBlur));
    shadow->setOffset(0, static_cast<int>(theme().cardShadowOffset));
    shadow->setColor(theme().cardShadow);
    setGraphicsEffect(shadow);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(1, 1, 1, 1);
    layout->setSpacing(0);

    // The bar that can be dragged: the mark, free space, ✕ and ✓.
    header_ = new QWidget(this);
    header_->setObjectName("formulaHeader");
    header_->setFixedHeight(30);
    header_->installEventFilter(this);
    auto* headerLayout = new QHBoxLayout(header_);
    headerLayout->setContentsMargins(10, 0, 8, 0);
    auto* mark = new QLabel("fx", header_);
    mark->setObjectName("formulaMark");
    headerLayout->addWidget(mark);
    headerLayout->addStretch(1);
    auto* cancel = new QToolButton(header_);
    cancel->setObjectName("formulaCancel");
    cancel->setText(QString::fromUtf8("✕"));
    cancel->setCursor(Qt::ArrowCursor);
    cancel->setToolTip("取消 (Esc)");
    headerLayout->addWidget(cancel);
    auto* accept = new QToolButton(header_);
    accept->setObjectName("formulaAccept");
    accept->setText(QString::fromUtf8("✓"));
    accept->setCursor(Qt::ArrowCursor);
    accept->setToolTip("确认 (Enter)");
    headerLayout->addWidget(accept);
    layout->addWidget(header_);

    auto* codeRow = new QHBoxLayout;
    codeRow->setContentsMargins(14, 8, 8, 4);
    codeRow->setSpacing(8);
    equals_ = new QLabel("=", this);
    equals_->setObjectName("formulaEquals");
    equals_->setStyleSheet("color: #1D2433;");
    codeRow->addWidget(equals_, 0, Qt::AlignTop);
    code_ = new CodeEdit(this, this);
    codeRow->addWidget(code_, 1);
    layout->addLayout(codeRow);

    status_ = new QLabel(this);
    status_->setObjectName("formulaStatus");
    layout->addWidget(status_);

    // The completion list never takes the focus from the code area.
    // Owned by the editor so that it goes with it; the tool flag keeps it above the editor.
    completion_ = new QListWidget(this);
    completion_->setObjectName("formulaCompletion");
    completion_->setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
    completion_->setAttribute(Qt::WA_ShowWithoutActivating);
    completion_->setFocusPolicy(Qt::NoFocus);
    completion_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    completion_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    completion_->setStyleSheet(
        "#formulaCompletion { background: #FFFFFF; border: 1px solid #D5DAE1; border-radius: 8px; padding: 4px;"
        " color: #1D2433; }"
        "#formulaCompletion::item { padding: 3px 10px; border-radius: 5px; height: 22px; }"
        "#formulaCompletion::item:selected { background: #DCEBFF; color: #1D2433; }");
    completion_->hide();
    connect(completion_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        applyCompletion(completion_->row(item));
    });

    previewTimer_ = new QTimer(this);
    previewTimer_->setSingleShot(true);
    previewTimer_->setInterval(kPreviewDelayMs);
    connect(previewTimer_, &QTimer::timeout, this, &FormulaPopupEditor::updatePreview);

    connect(code_, &QTextEdit::textChanged, this, &FormulaPopupEditor::onTextChanged);
    connect(code_, &QTextEdit::cursorPositionChanged, this, &FormulaPopupEditor::updateActiveReference);
    connect(accept, &QToolButton::clicked, this, &FormulaPopupEditor::accept);
    connect(cancel, &QToolButton::clicked, this, &FormulaPopupEditor::cancel);

    code_->setFunctions(session_.formulas().callableNames());
    setZoom(1.0);
}

FormulaPopupEditor::~FormulaPopupEditor()
{
    // The children go with the widget, and tearing the syntax highlighter down
    // still changes the document: nothing of theirs may reach this object meanwhile.
    for (QObject* child : children()) {
        child->disconnect(this);
    }
    completion_->hide();
}

void FormulaPopupEditor::open(const core::CellKey& cell, const QRectF& anchor, const QString& initial)
{
    cell_ = cell;
    const core::Table* table = session_.model().tableById(cell.tableId);
    where_ = table != nullptr ? formula::Location{cell.tableId, table->rowPos(cell.rowId), table->colPos(cell.colId)}
                              : formula::Location{};
    activeReference_.reset();

    // While the text is set nothing is compiled; one pass follows.
    opening_ = true;
    code_->setPlainText(initial);
    opening_ = false;
    code_->moveCursor(QTextCursor::End);
    resize(std::max(kMinWidth, static_cast<int>(anchor.width()) * 2 + 120), kPanelHeight);
    moveAbove(anchor);
    show();
    raise();
    code_->setFocus();
    recompile();
    updatePreview();
}

void FormulaPopupEditor::close()
{
    completion_->hide();
    previewTimer_->stop();
    hide();
}

QString FormulaPopupEditor::source() const
{
    return code_->toPlainText();
}

void FormulaPopupEditor::insertText(const QString& text)
{
    if (text.isEmpty()) {
        return;
    }
    // The "=" that opened the editor is not part of the formula.
    if (text.startsWith('=') && code_->toPlainText().trimmed().isEmpty()) {
        code_->insertPlainText(text.mid(1));
    } else {
        code_->insertPlainText(text);
    }
}

int FormulaPopupEditor::referenceAt(int position) const
{
    const QString text = code_->toPlainText();
    for (const formula::PillSpan& span : compiled_.sourceSpans) {
        const int start = textPositionOf(text, span.start);
        const int end = textPositionOf(text, span.start + span.length);
        if (position >= start && position <= end) {
            return span.slot;
        }
    }
    return -1;
}

void FormulaPopupEditor::setActiveSlot(int slot)
{
    if (slot < 0) {
        activeReference_.reset();
    } else {
        activeReference_ = slot;
    }
    code_->viewport()->update();
    publishHighlights();
    emit referenceActivated(slot);
}

int FormulaPopupEditor::insertReference(const QString& referenceText)
{
    QTextCursor cursor = code_->textCursor();
    int insertedAt = cursor.position();
    const QString before = code_->toPlainText();
    if (activeReference_.has_value() && *activeReference_ >= 0
        && *activeReference_ < static_cast<int>(compiled_.sourceSpans.size())) {
        // A reference is active: the pick replaces it.
        const formula::PillSpan& span = compiled_.sourceSpans[static_cast<std::size_t>(*activeReference_)];
        const int start = textPositionOf(before, span.start);
        cursor.setPosition(start);
        cursor.setPosition(textPositionOf(before, span.start + span.length), QTextCursor::KeepAnchor);
        insertedAt = start;
    }
    cursor.insertText(referenceText);
    recompile();

    // What was inserted is the reference to adjust next.
    const QString after = code_->toPlainText();
    const int end = insertedAt + referenceText.size();
    int slot = -1;
    for (const formula::PillSpan& span : compiled_.sourceSpans) {
        if (textPositionOf(after, span.start) <= end && end <= textPositionOf(after, span.start + span.length)) {
            slot = span.slot;
            break;
        }
    }
    QTextCursor caret = code_->textCursor();
    caret.setPosition(end);
    code_->setTextCursor(caret);
    setActiveSlot(slot);
    return slot;
}

std::optional<int> FormulaPopupEditor::activeReference() const
{
    return activeReference_;
}

void FormulaPopupEditor::setZoom(double zoom)
{
    zoom_ = zoom;
    const double factor = std::max(0.5, zoom);
    code_->setFont(theme().monospace(theme().baseFontSize * factor));
    equals_->setFont(theme().monospace(theme().baseFontSize * factor));
    status_->setFont(theme().sans(theme().chromeFontSize * factor));
    code_->document()->setDefaultFont(code_->font());
}

void FormulaPopupEditor::moveAbove(const QRectF& anchor)
{
    // Below the cell; above it when the panel would leave the viewport.
    QPoint target(static_cast<int>(anchor.left()), static_cast<int>(anchor.bottom()) + 6);
    if (parentWidget() != nullptr) {
        if (target.y() + height() > parentWidget()->height()) {
            target.setY(static_cast<int>(anchor.top()) - height() - 6);
        }
        target.setX(std::clamp(target.x(), 0, std::max(0, parentWidget()->width() - width())));
        target.setY(std::clamp(target.y(), 0, std::max(0, parentWidget()->height() - height())));
    }
    move(target);
}

void FormulaPopupEditor::accept()
{
    const QString text = source();
    close();
    emit committed(text);
}

void FormulaPopupEditor::cancel()
{
    close();
    emit cancelled();
}

void FormulaPopupEditor::onTextChanged()
{
    if (opening_) {
        return;
    }
    recompile();
    showCompletion();
    previewTimer_->start();
}

void FormulaPopupEditor::recompile()
{
    compiled_ = session_.formulas().compile(where_, code_->toPlainText().toStdString());
    code_->viewport()->update();
    publishHighlights();
}

void FormulaPopupEditor::updateActiveReference()
{
    const int slot = referenceAt(code_->textCursor().position());
    const bool same = (slot >= 0) == activeReference_.has_value() && (slot < 0 || *activeReference_ == slot);
    if (same) {
        return;
    }
    if (slot >= 0) {
        activeReference_ = slot;
    } else {
        activeReference_.reset();
    }
    code_->viewport()->update();
    publishHighlights();
}

void FormulaPopupEditor::publishHighlights()
{
    const core::DocumentModel& model = session_.model();
    std::vector<ReferenceHighlight> highlights;
    for (const formula::PillSpan& span : compiled_.sourceSpans) {
        const formula::RefSlot& ref = compiled_.ir.refs[static_cast<std::size_t>(span.slot)];
        const auto bounds = formula::FormulaCompiler::resolveReference(model, ref, where_);
        if (!bounds.has_value()) {
            continue;
        }
        ReferenceHighlight highlight;
        highlight.tableId = ref.tableId;
        highlight.range = CellRange{bounds->row1, bounds->col1, bounds->row2, bounds->col2};
        highlight.color = referenceColor(span.slot);
        highlight.slot = span.slot;
        highlight.active = activeReference_.has_value() && *activeReference_ == span.slot;
        highlights.push_back(highlight);
    }
    highlights_ = highlights;
    emit referencesChanged(highlights);
}

std::vector<FormulaPopupEditor::PillRect> FormulaPopupEditor::pillRectangles() const
{
    std::vector<PillRect> pills;
    const QString text = code_->toPlainText();
    for (const formula::PillSpan& span : compiled_.sourceSpans) {
        QTextCursor start = code_->textCursor();
        start.setPosition(textPositionOf(text, span.start));
        QTextCursor end = code_->textCursor();
        const int endPosition = textPositionOf(text, span.start + span.length);
        end.setPosition(endPosition);

        // A reference does not wrap, but a line break may sit inside a long
        // one: a rectangle per line then.
        QTextCursor line = start;
        while (line.position() <= endPosition && line.block().isValid()) {
            QTextCursor lineEnd = line;
            lineEnd.movePosition(QTextCursor::EndOfBlock);
            const bool last = lineEnd.position() >= endPosition;
            if (last) {
                lineEnd = end;
            }
            const QRect first = code_->cursorRect(line);
            const QRect lastRect = code_->cursorRect(lineEnd);
            PillRect pill;
            pill.color = referenceColor(span.slot);
            pill.active = activeReference_.has_value() && *activeReference_ == span.slot;
            pill.rect = QRect(first.left(), first.top(), std::max(6, lastRect.right() - first.left() + 1), first.height());
            pills.push_back(pill);
            if (last || !lineEnd.movePosition(QTextCursor::NextBlock)) {
                break;
            }
            line = lineEnd;
            line.movePosition(QTextCursor::StartOfBlock);
        }
    }
    return pills;
}

void FormulaPopupEditor::updatePreview()
{
    const QString text = source();
    if (text.trimmed().isEmpty()) {
        status_->setStyleSheet("color: #6B7280;");
        status_->setText("输入公式，例如 SUM(A1:A10)；点击画布上的单元格可以插入引用");
        return;
    }
    std::string error;
    const auto value = session_.formulas().preview(where_, text.toStdString(), &error);
    if (value.has_value()) {
        const core::FormatContext context{0, session_.model().settings().defaultCurrency};
        const std::string shown = value->type() == core::CellValueType::Json ? value->text()
                                                                              : core::ValueFormatter::text(*value, core::CellFormat{}, context);
        status_->setStyleSheet("color: #1D2433;");
        status_->setText("预览: " + QString::fromStdString(shown));
        return;
    }
    status_->setStyleSheet("color: #C62828;");
    status_->setText("错误: " + QString::fromStdString(error));
}

void FormulaPopupEditor::showCompletion()
{
    // The word being typed: the identifier that ends at the caret.
    QTextCursor cursor = code_->textCursor();
    const int position = cursor.position();
    cursor.movePosition(QTextCursor::StartOfBlock);
    const QString line = cursor.block().text().left(position - cursor.position());
    const auto match = trailingWord().match(line);
    const auto odd = [](const QString& text, QChar mark) {
        return std::count(text.begin(), text.end(), mark) % 2 == 1;
    };
    if (!match.hasMatch() || odd(line, QChar('"')) || odd(line, QChar('\'')) || line.contains("//")) {
        completion_->hide();
        return;
    }
    const QString typed = match.captured();
    const QString before = line.left(match.capturedStart());
    const bool afterDot = before.endsWith('.');
    const bool afterColons = before.endsWith("::");

    completion_->clear();
    const auto offer = [this, &typed](const QString& name, const char* kind) {
        if (!name.startsWith(typed, Qt::CaseInsensitive) || completion_->count() >= kCompletionRows) {
            return;
        }
        auto* item = new QListWidgetItem(name + "    " + QString::fromUtf8(kind), completion_);
        item->setData(Qt::UserRole, name);
        item->setData(Qt::UserRole + 1, QString::fromUtf8(kind));
    };
    if (afterColons) {
        for (const core::Grid* grid : session_.model().grids()) {
            offer(QString::fromStdString(grid->name()), kTableKind);
        }
    } else {
        if (!afterDot) {
            for (const std::string& name : session_.formulas().callableNames()) {
                offer(QString::fromStdString(name), kFunctionKind);
            }
        }
        for (const char* name : kRangeMethods) {
            offer(QString::fromLatin1(name), kMethodKind);
        }
    }
    if (completion_->count() == 0) {
        completion_->hide();
        return;
    }
    completion_->setCurrentRow(0);
    int width = 200;
    for (int i = 0; i < completion_->count(); ++i) {
        width = std::max(width, completion_->visualItemRect(completion_->item(i)).width() + 44);
    }
    completion_->resize(width, completion_->count() * kCompletionRowHeight + 10);
    completion_->move(code_->viewport()->mapToGlobal(code_->cursorRect().bottomLeft()) + QPoint(0, 4));
    completion_->show();
}

void FormulaPopupEditor::applyCompletion(int row)
{
    QListWidgetItem* item = completion_->item(row);
    if (item == nullptr) {
        completion_->hide();
        return;
    }
    const QString name = item->data(Qt::UserRole).toString();
    const QString kind = item->data(Qt::UserRole + 1).toString();

    // Replace what was typed of the name.
    QTextCursor cursor = code_->textCursor();
    const int end = cursor.position();
    QTextCursor lineStart = cursor;
    lineStart.movePosition(QTextCursor::StartOfBlock);
    const QString line = lineStart.block().text().left(end - lineStart.position());
    const auto match = trailingWord().match(line);
    cursor.setPosition(match.hasMatch() ? end - match.capturedLength() : end);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    QString insertion = name;
    const bool callable = kind == QString::fromUtf8(kFunctionKind) || kind == QString::fromUtf8(kMethodKind);
    if (callable) {
        insertion += "(";
    } else if (kind == QString::fromUtf8(kTableKind)) {
        insertion += "::";
    }
    cursor.insertText(insertion);
    completion_->hide();
    code_->setFocus();
}

void FormulaPopupEditor::showLockMenu(int slot)
{
    if (slot < 0 || slot >= static_cast<int>(compiled_.ir.refs.size())) {
        return;
    }
    using Compiler = formula::FormulaCompiler;
    const formula::RefSlot& ref = compiled_.ir.refs[static_cast<std::size_t>(slot)];
    const auto bounds = Compiler::resolveReference(session_.model(), ref, where_);
    if (!bounds.has_value()) {
        return;
    }
    Compiler::CellRect rect{bounds->row1, bounds->col1, bounds->row2, bounds->col2};
    rect.wholeRows = ref.kind == formula::RefSlot::Kind::RowRange;
    rect.wholeColumns = ref.kind == formula::RefSlot::Kind::ColRange;

    struct Choice {
        const char* text;
        Compiler::ReferenceLocks locks;
    };
    const Choice choices[]{
        {"相对引用（填充时自动调整）", Compiler::ReferenceLocks{}},
        {"保留行（如 A$1）", Compiler::ReferenceLocks{true, false, true, false}},
        {"保留列（如 $A1）", Compiler::ReferenceLocks{false, true, false, true}},
        {"保留行与列（如 $A$1）", Compiler::ReferenceLocks{true, true, true, true}},
    };
    QMenu menu(this);
    for (const Choice& choice : choices) {
        menu.addAction(QString::fromUtf8(choice.text), this, [this, slot, rect, locks = choice.locks, ref] {
            const std::string text = Compiler::referenceText(session_.model(), where_, ref.tableId, rect, locks, ref.explicitTable);
            replaceReference(slot, QString::fromStdString(text));
        });
    }
    menu.exec(QCursor::pos());
}

void FormulaPopupEditor::replaceReference(int slot, const QString& text)
{
    if (slot < 0 || slot >= static_cast<int>(compiled_.sourceSpans.size())) {
        return;
    }
    const formula::PillSpan& span = compiled_.sourceSpans[static_cast<std::size_t>(slot)];
    const QString source = code_->toPlainText();
    QTextCursor cursor = code_->textCursor();
    cursor.setPosition(textPositionOf(source, span.start));
    cursor.setPosition(textPositionOf(source, span.start + span.length), QTextCursor::KeepAnchor);
    cursor.insertText(text);
    recompile();
    activeReference_ = slot;
    code_->viewport()->update();
    publishHighlights();
}

bool FormulaPopupEditor::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == header_) {
        // Only a mouse event is a mouse event: the cast waits for the type.
        const QEvent::Type type = event->type();
        if (type == QEvent::MouseButtonPress || type == QEvent::MouseMove || type == QEvent::MouseButtonRelease) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (type == QEvent::MouseButtonPress) {
                dragOffset_ = mouse->pos();
            } else if (type == QEvent::MouseButtonRelease) {
                dragOffset_.reset();
            } else if (dragOffset_.has_value()) {
                const QPoint wanted = pos() + mouse->pos() - *dragOffset_;
                if (parentWidget() != nullptr) {
                    move(QPoint(std::clamp(wanted.x(), 0, std::max(0, parentWidget()->width() - width())),
                        std::clamp(wanted.y(), 0, std::max(0, parentWidget()->height() - 30))));
                } else {
                    move(wanted);
                }
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

} // namespace ousia::ui
