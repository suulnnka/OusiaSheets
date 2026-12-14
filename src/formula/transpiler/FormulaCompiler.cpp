#include "formula/transpiler/FormulaCompiler.h"

#include "core/model/Document.h"
#include "core/model/Grid.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/util/ColumnLabel.h"
#include "core/util/Text.h"
#include "formula/lexer/JsTokenizer.h"

#include <algorithm>
#include <charconv>
#include <functional>
#include <unordered_set>
#include <utility>

namespace ousia::formula {

namespace {

constexpr std::size_t kNpos = std::string::npos;
// "$" plus more digits than this is an identifier, not a row offset.
constexpr std::int64_t kMaxRowDelta = 1000000;
constexpr std::size_t kMaxCellNameLetters = 4;

template <typename T, std::size_t N>
bool contains(const T (&array)[N], std::string_view word)
{
    for (const auto& item : array) {
        if (item == word) {
            return true;
        }
    }
    return false;
}

bool isReservedWord(std::string_view word)
{
    static constexpr std::string_view kWords[]{
        "abstract", "any", "as", "async", "await", "boolean", "break", "byte", "case", "catch", "char", "class",
        "const", "continue", "debugger", "default", "delete", "do", "double", "else", "enum", "export", "extends",
        "false", "final", "finally", "float", "for", "from", "function", "get", "goto", "if", "implements",
        "import", "in", "instanceof", "int", "interface", "let", "long", "native", "new", "null", "of", "package",
        "private", "protected", "public", "return", "set", "short", "static", "super", "switch", "synchronized",
        "this", "throw", "throws", "transient", "true", "try", "typeof", "undefined", "var", "void", "volatile",
        "while", "with", "yield"};
    return contains(kWords, word);
}

bool isDeclarationWord(std::string_view word)
{
    return word == "var" || word == "let" || word == "const";
}

// A formula starting with one of these is a statement block.
bool isStatementKeyword(std::string_view word)
{
    static constexpr std::string_view kWords[]{"const", "let", "var", "return", "if", "for", "while", "do",
        "switch", "try", "function", "class", "throw"};
    return contains(kWords, word);
}

bool isAsciiLetter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

// As the tokenizer sees it: a letter, a digit, "_" or "$", or any byte of a
// multi-byte character.
bool isIdentifierChar(char c)
{
    return isAsciiLetter(c) || isDigit(c) || c == '_' || c == '$' || static_cast<unsigned char>(c) >= 0x80;
}

std::optional<std::int64_t> parseDigits(std::string_view digits)
{
    if (digits.empty() || digits.size() > 9) {
        return std::nullopt;
    }
    std::int64_t value = 0;
    for (const char c : digits) {
        if (!isDigit(c)) {
            return std::nullopt;
        }
        value = value * 10 + (c - '0');
    }
    return value;
}

// A cell name as the grammar spells it (doc 04 section 2.4): capital letters
// and a row number, "B2" or "AA10". Row 0 is the header row, the data rows
// are counted from 1. Lower case never names a cell.
struct CellName {
    int col = -1;
    std::int64_t row = -1;
};

std::optional<CellName> parseCellName(std::string_view text)
{
    std::size_t i = 0;
    while (i < text.size() && text[i] >= 'A' && text[i] <= 'Z') {
        ++i;
    }
    const std::string_view letters = text.substr(0, i);
    if (letters.empty() || letters.size() > kMaxCellNameLetters) {
        return std::nullopt;
    }
    const auto row = parseDigits(text.substr(i));
    const auto col = core::columnIndex(letters);
    if (!row || !col) {
        return std::nullopt;
    }
    return CellName{*col, *row};
}

// A column named by its letter: capital letters and nothing else, "B", "AA".
std::optional<int> parseColumnLetters(std::string_view text)
{
    if (text.empty() || text.size() > 3) {
        return std::nullopt;
    }
    for (const char c : text) {
        if (c < 'A' || c > 'Z') {
            return std::nullopt;
        }
    }
    return core::columnIndex(text);
}

// The title of a column: what a formula may name it by. Tables show the text
// of their header row, query tables their result column name.
std::string columnTitleOf(const core::Grid& grid, int colPos)
{
    if (const auto* table = dynamic_cast<const core::Table*>(&grid)) {
        return table->columnTitle(colPos);
    }
    if (const auto* query = dynamic_cast<const core::QueryTable*>(&grid)) {
        return colPos >= 0 && colPos < static_cast<int>(query->result.columns.size())
            ? query->result.columns[static_cast<std::size_t>(colPos)]
            : std::string();
    }
    return {};
}

// Collects every identifier a formula declares anywhere (locals, parameters,
// catch bindings, class and function names). A declared identifier is never
// read as a reference, whatever block it was declared in: treating the names
// flat keeps the rule predictable, and the only cost is that a formula which
// shadows a column name in an inner block cannot also use that name for the
// column in an outer block.
class DeclarationCollector {
public:
    const std::unordered_set<std::string>& names() const { return names_; }

    void collect(const std::vector<Token>& tokens)
    {
        for (std::size_t i = 0; i < tokens.size(); ++i) {
            const Token& token = tokens[i];
            if (token.type != TokenType::Ident) {
                // "(a, b) =>": the parameter list ends right before the arrow.
                if (token.is(")") && i + 1 < tokens.size() && tokens[i + 1].is("=>")) {
                    collectParams(tokens, openOf(tokens, i));
                    continue;
                }
                // "method(a, b) {": parameters of a method or a named function
                // expression, as opposed to "if (x) {" and friends.
                if (token.is(")") && i + 1 < tokens.size() && tokens[i + 1].is("{")) {
                    const std::size_t open = openOf(tokens, i);
                    if (open > 0 && tokens[open - 1].type == TokenType::Ident && !isReservedWord(tokens[open - 1].text)) {
                        collectParams(tokens, open);
                    }
                }
                continue;
            }
            const std::string_view word = token.text;
            if (isDeclarationWord(word)) {
                i = collectDeclarators(tokens, i + 1);
            } else if (word == "function") {
                std::size_t j = i + 1;
                if (j < tokens.size() && tokens[j].type == TokenType::Ident) {
                    add(tokens[j].text);
                    ++j;
                }
                if (j < tokens.size() && tokens[j].is("(")) {
                    collectParams(tokens, j);
                    i = j;
                }
            } else if (word == "class") {
                if (i + 1 < tokens.size() && tokens[i + 1].type == TokenType::Ident) {
                    add(tokens[i + 1].text);
                }
            } else if (word == "catch") {
                if (i + 1 < tokens.size() && tokens[i + 1].is("(")) {
                    collectParams(tokens, i + 1);
                }
            } else if (word == "for") {
                // "for (x of …)" assigns to an existing variable.
                const bool plain = i + 4 < tokens.size() && tokens[i + 1].is("(")
                    && tokens[i + 2].type == TokenType::Ident && !isDeclarationWord(tokens[i + 2].text)
                    && (tokens[i + 3].text == "of" || tokens[i + 3].text == "in");
                if (plain) {
                    add(tokens[i + 2].text);
                }
            } else if (i + 1 < tokens.size() && tokens[i + 1].is("=>")) {
                add(word); // single-parameter arrow function
            }
        }
    }

private:
    static std::size_t openOf(const std::vector<Token>& tokens, std::size_t close)
    {
        int depth = 0;
        for (std::size_t k = close + 1; k-- > 0;) {
            const Token& token = tokens[k];
            if (token.is(")") || token.is("]") || token.is("}")) {
                ++depth;
            } else if (token.is("(") || token.is("[") || token.is("{")) {
                if (depth == 0) {
                    return k;
                }
                --depth;
            }
        }
        return 0;
    }

    void add(std::string_view name)
    {
        names_.emplace(name);
    }

    // "var a = 1, {b, c: d} = obj;" — returns the index after the list.
    std::size_t collectDeclarators(const std::vector<Token>& tokens, std::size_t i)
    {
        bool expectBinding = true;
        while (i < tokens.size()) {
            const Token& token = tokens[i];
            if (expectBinding) {
                if (token.type == TokenType::Ident) {
                    add(token.text);
                    expectBinding = false;
                    ++i;
                } else if (token.is("{") || token.is("[")) {
                    i = collectPattern(tokens, i);
                    expectBinding = false;
                } else {
                    return i;
                }
            } else if (token.is("=")) {
                // Skip the initializer up to the next comma or statement end.
                ++i;
                int depth = 0;
                while (i < tokens.size()) {
                    const Token& inner = tokens[i];
                    if (inner.is("(") || inner.is("[") || inner.is("{")) {
                        ++depth;
                    } else if (inner.is(")") || inner.is("]") || inner.is("}")) {
                        if (depth == 0) {
                            return i;
                        }
                        --depth;
                    } else if (depth == 0 && (inner.is(",") || inner.is(";"))) {
                        break;
                    }
                    ++i;
                }
                if (i < tokens.size() && tokens[i].is(",")) {
                    ++i;
                    expectBinding = true;
                } else {
                    return i;
                }
            } else if (token.is(",")) {
                ++i;
                expectBinding = true;
            } else {
                return i;
            }
        }
        return i;
    }

    // Destructuring pattern: declares the bound identifiers, not the keys or
    // anything inside a default value.
    std::size_t collectPattern(const std::vector<Token>& tokens, std::size_t open)
    {
        const bool objectPattern = tokens[open].is("{");
        std::vector<char> skipDefault;
        for (std::size_t k = open; k < tokens.size(); ++k) {
            const Token& token = tokens[k];
            if (token.is("{") || token.is("[")) {
                skipDefault.push_back(0);
                continue;
            }
            if (token.is("}") || token.is("]")) {
                if (skipDefault.size() == 1) {
                    return k + 1;
                }
                skipDefault.pop_back();
                continue;
            }
            char& skip = skipDefault.back();
            if (token.is("=")) {
                skip = 1;
                continue;
            }
            if (token.is(",")) {
                skip = 0;
                continue;
            }
            if (token.type == TokenType::Ident && !skip) {
                const bool isKey = objectPattern && k + 1 < tokens.size() && tokens[k + 1].is(":");
                if (!isKey) {
                    add(token.text);
                }
            }
        }
        return tokens.size();
    }

    // Parameter list or catch clause: same shape as an array pattern.
    void collectParams(const std::vector<Token>& tokens, std::size_t open)
    {
        std::vector<char> skipDefault;
        for (std::size_t k = open; k < tokens.size(); ++k) {
            const Token& token = tokens[k];
            if (token.is("(") || token.is("[") || token.is("{")) {
                skipDefault.push_back(0);
                continue;
            }
            if (token.is(")") || token.is("]") || token.is("}")) {
                skipDefault.pop_back();
                if (skipDefault.empty()) {
                    return;
                }
                continue;
            }
            char& skip = skipDefault.back();
            if (token.is("=")) {
                skip = 1;
            } else if (token.is(",")) {
                skip = 0;
            } else if (token.type == TokenType::Ident && !skip) {
                const bool isKey = k + 1 < tokens.size() && tokens[k + 1].is(":");
                if (!isKey) {
                    add(token.text);
                }
            }
        }
    }

    std::unordered_set<std::string> names_;
};

} // namespace

// ---------------------------------------------------------------------------------------------
// Transpiler: tokens -> template + references
// ---------------------------------------------------------------------------------------------

namespace {

class Transpiler {
public:
    Transpiler(std::string_view source, const std::vector<Token>& tokens, const FormulaCompiler::Environment& env,
        const std::unordered_set<std::string>& declared)
        : source_(source), tokens_(tokens), env_(env), declared_(declared)
    {
        contexts_.push_back(Context{Context::Kind::Top});
    }

    // Where the references stand in the source; valid after run().
    const std::vector<PillSpan>& spans() const { return spans_; }
    void run(FormulaIr& ir)
    {
        ir_ = &ir;
        bool pendingThunk = false; // the next "," / ")" belong to a thunked call

        for (std::size_t i = 0; i < tokens_.size(); ++i) {
            const Token& token = tokens_[i];
            std::size_t allEnd = 0;
            if (token.type == TokenType::Ident && tryAll(i, allEnd)) {
                i = allEnd - 1;
                continue;
            }
            if (token.type == TokenType::Ident && tryThunkedCall(i, pendingThunk)) {
                continue;
            }
            if (canStartReference(i)) {
                RefSlot ref;
                const int used = parseReference(i, ref);
                if (used > 0) {
                    ref.slot = static_cast<int>(ir_->refs.size());
                    const std::size_t last = i + static_cast<std::size_t>(used) - 1;
                    copyUpTo(token.offset);
                    out_ += ref.isSingleValue() ? "__C(" : "__R(";
                    out_ += std::to_string(ref.slot);
                    out_ += ')';
                    copied_ = endOf(tokens_[last]);
                    spans_.push_back(PillSpan{token.offset, copied_ - token.offset, ref.slot});
                    ir_->refs.push_back(std::move(ref));
                    // The tokens of the reference — a range's ":" included —
                    // never reach emit(), so a range colon is never taken for
                    // the colon of a conditional expression.
                    i = last;
                    noteValue(contexts_.back());
                    continue;
                }
            }
            emit(token, i, pendingThunk);
        }
        copyUpTo(source_.size());
        // What surrounds the formula is not part of it: the stored source and
        // the rendered one both start at the first token.
        ir.text = core::trimCopy(out_);
    }

private:
    struct Context {
        enum class Kind { Top, Paren, Bracket, Object, Block };
        Kind kind = Kind::Top;
        // "?" at this level whose branch colon is still to come.
        int ternaries = 0;
        bool statementStart = false;
        bool casePending = false;
        // Object: the next token is a property key or a shorthand.
        bool keyPosition = false;
        // Paren: the arguments are emitted as thunks (IFERROR & friends).
        bool thunked = false;
        // Paren opened by "${": closed by the "}" of the template hole.
        bool templateHole = false;
    };

    enum class ColonKind { None, Case, Ternary, Label, Key };

    // A column as a reference names it: by its letter or by its header title,
    // spelled with or without brackets.
    struct ColumnName {
        std::string text;
        bool bracketed = false;
        std::size_t lastToken = 0; // the identifier, or the closing bracket
        std::size_t textEnd = 0;   // byte offset just past the name
    };

    struct ResolvedColumn {
        core::EntityId colId = core::kInvalidId;
        bool byTitle = false;
    };

    std::size_t endOf(const Token& token) const { return token.offset + token.text.size(); }

    void copyUpTo(std::size_t offset)
    {
        out_.append(source_, copied_, offset - copied_);
        copied_ = offset;
    }

    // Copies everything up to the token, then writes *replacement* instead of it.
    void replace(const Token& token, std::string_view replacement)
    {
        copyUpTo(token.offset);
        out_ += replacement;
        copied_ = endOf(token);
    }

    // An expression value ends whatever statement or property key came before.
    static void noteValue(Context& context)
    {
        context.statementStart = false;
        context.keyPosition = false;
    }

    bool isDeclared(std::string_view name) const { return declared_.find(std::string(name)) != declared_.end(); }

    bool isFollowedByCall(std::size_t i) const { return i + 1 < tokens_.size() && tokens_[i + 1].is("("); }

    bool isAfterDot(std::size_t i) const
    {
        return i > 0 && (tokens_[i - 1].is(".") || tokens_[i - 1].is("?."));
    }

    // Whether an expression may begin at *index*: after an operator, an
    // opening bracket, a comma, or a keyword like "return"; not after a
    // value, which is what tells "a[0]" from a bracketed column name.
    bool startsExpression(std::size_t index) const
    {
        if (index == 0) {
            return true;
        }
        const Token& prev = tokens_[index - 1];
        if (prev.is(".") || prev.is("?.")) {
            return false; // "obj.[key]" and "obj?.[key]" are member accesses
        }
        if (prev.type == TokenType::Ident) {
            static constexpr std::string_view kWords[]{"return", "typeof", "case", "in", "of", "instanceof",
                "new", "delete", "void", "throw", "yield", "await", "else", "do"};
            return contains(kWords, prev.text);
        }
        if (prev.type != TokenType::Punct) {
            return false;
        }
        static constexpr std::string_view kValues[]{")", "]", "}", ";", "=>", "++", "--"};
        return !contains(kValues, prev.text);
    }

    void noteCall(std::size_t i)
    {
        const std::string_view name = tokens_[i].text;
        static constexpr std::string_view kVolatile[]{"RAND", "RANDBETWEEN", "NOW", "TODAY"};
        if (contains(kVolatile, name)) {
            ir_->usesVolatile = true;
        }
        const bool moduleCall = isAfterDot(i) && i >= 2 && tokens_[i - 2].type == TokenType::Ident
            && std::find(env_.customModules.begin(), env_.customModules.end(), tokens_[i - 2].text) != env_.customModules.end();
        const bool plainCall = !isAfterDot(i) && std::find(env_.customFunctions.begin(), env_.customFunctions.end(), name) != env_.customFunctions.end();
        if ((moduleCall || plainCall) && std::find(ir_->customFunctions.begin(), ir_->customFunctions.end(), name) == ir_->customFunctions.end()) {
            ir_->customFunctions.emplace_back(name);
        }
    }

    // Whether the reference grammar may start at token *i*.
    bool canStartReference(std::size_t i) const
    {
        const Token& token = tokens_[i];
        if (token.type != TokenType::Ident && token.type != TokenType::String && !token.is("[")) {
            return false;
        }
        // Property names, calls and statement labels are always JavaScript.
        if (isAfterDot(i) || isFollowedByCall(i)) {
            return false;
        }
        if (i > 0 && (tokens_[i - 1].text == "break" || tokens_[i - 1].text == "continue")) {
            return false;
        }
        const Context& ctx = contexts_.back();
        if (ctx.kind == Context::Kind::Object && ctx.keyPosition) {
            return false;
        }
        // "foo:" at the start of a statement is a label.
        if (ctx.kind == Context::Kind::Block && ctx.statementStart && i + 1 < tokens_.size() && tokens_[i + 1].is(":")) {
            return false;
        }
        if (token.is("[")) {
            // A bracketed column name begins an expression; "a[0]" and the
            // "[key]" of an object literal do not.
            if (ctx.kind == Context::Kind::Object && ctx.keyPosition) {
                return false;
            }
            return startsExpression(i);
        }
        if (token.type == TokenType::Ident && isDeclared(token.text)) {
            return false;
        }
        return true;
    }

    // Whether the ":" at *colonIndex* can be the separator of a range. Within
    // a conditional expression the colon normally closes the "?", but
    // "cond ? A1:B2 : C3" has a second colon for that, so a range is still
    // meant; with two open "?" (nested conditionals) it never is.
    bool colonSeparatesRange(std::size_t colonIndex) const
    {
        const Context& context = contexts_.back();
        if (context.casePending) {
            return false;
        }
        if (context.ternaries == 0) {
            return true;
        }
        if (context.ternaries >= 2) {
            return false;
        }
        int depth = 0;
        for (std::size_t k = colonIndex + 1; k < tokens_.size(); ++k) {
            const Token& token = tokens_[k];
            if (token.is("(") || token.is("[") || token.is("{")) {
                ++depth;
            } else if (token.is(")") || token.is("]") || token.is("}")) {
                if (depth == 0) {
                    return false;
                }
                --depth;
            } else if (depth == 0 && (token.is(";") || token.is(","))) {
                return false;
            } else if (depth == 0 && token.is(":")) {
                return true;
            }
        }
        return false;
    }

    static bool isNameToken(const Token& token)
    {
        return token.type == TokenType::String || (token.type == TokenType::Ident && !isReservedWord(token.text));
    }

    static std::string nameOf(const Token& token)
    {
        if (token.type == TokenType::Ident) {
            return std::string(token.text);
        }
        const std::string_view inner = token.text.substr(1, token.text.size() - 2);
        std::string name;
        name.reserve(inner.size());
        for (std::size_t i = 0; i < inner.size(); ++i) {
            if (inner[i] == '\\' && i + 1 < inner.size()) {
                ++i;
            }
            name.push_back(inner[i]);
        }
        return name;
    }

    // The formula's own table; null when formulas are compiled without a
    // document (the script library's quick test).
    core::Grid* ownGrid() const
    {
        return env_.document != nullptr ? env_.document->gridById(env_.where.tableId) : nullptr;
    }

    core::Grid* resolveGrid(const std::string& sheet, const std::string& table, bool qualified) const
    {
        if (env_.document == nullptr) {
            return nullptr;
        }
        const core::DocumentModel& document = *env_.document;
        if (qualified) {
            return document.gridByQualifiedPath(sheet, table);
        }
        const core::Sheet* own = document.sheetOfObject(env_.where.tableId);
        if (own != nullptr) {
            return document.gridByName(own->id, table);
        }
        // A free expression (the quick test, the command line) has no sheet of
        // its own: a name that belongs to one table of the document does.
        core::Grid* found = nullptr;
        for (core::Grid* grid : document.grids()) {
            if (grid->name() == table) {
                if (found != nullptr) {
                    return nullptr; // ambiguous: the sheet has to be named too
                }
                found = grid;
            }
        }
        return found;
    }

    // The table a reference with *qualifiers* name parts in front belongs to;
    // a bare reference means the formula's own table.
    core::Grid* referenceGrid(const std::string& sheet, const std::string& table, int qualifiers) const
    {
        if (qualifiers == 0) {
            return ownGrid();
        }
        return resolveGrid(sheet, qualifiers == 2 ? table : sheet, qualifiers == 2);
    }

    core::EntityId rowIdAt(const core::Grid* grid, std::int64_t row) const
    {
        // A row's number is its position: 0 the header row, 1.. the data rows.
        if (grid == nullptr || row < 0) {
            return core::kInvalidId;
        }
        // A query table numbers its rows by position, also the ones its
        // query has not produced yet.
        if (grid->isQueryTable()) {
            return static_cast<core::EntityId>(row + 1);
        }
        return grid->rowIdAt(static_cast<int>(row));
    }

    core::EntityId colIdAt(const core::Grid* grid, int col) const
    {
        if (grid == nullptr || col < 0) {
            return core::kInvalidId;
        }
        if (grid->isQueryTable()) {
            return static_cast<core::EntityId>(col + 1);
        }
        return grid->colIdAt(col);
    }

    // Reads the column name starting at *j*: a letter run or a title as one
    // identifier, or a title in brackets.
    bool readColumnName(std::size_t j, ColumnName& out) const
    {
        if (j >= tokens_.size()) {
            return false;
        }
        const Token& token = tokens_[j];
        if (token.is("[")) {
            int depth = 0;
            for (std::size_t k = j; k < tokens_.size(); ++k) {
                if (tokens_[k].is("[")) {
                    ++depth;
                } else if (tokens_[k].is("]") && --depth == 0) {
                    const std::size_t start = endOf(tokens_[j]);
                    out.text.assign(source_.substr(start, tokens_[k].offset - start));
                    out.bracketed = true;
                    out.lastToken = k;
                    out.textEnd = endOf(tokens_[k]);
                    // "[]" and "[1, 2]" are array literals, and so is "[0]":
                    // a title may start with a digit ("[2026 单价]"), but a
                    // number alone in brackets is a number.
                    if (k == j + 2 && tokens_[j + 1].type == TokenType::Number) {
                        return false;
                    }
                    return true;
                }
            }
            return false;
        }
        if (token.type != TokenType::Ident) {
            return false;
        }
        // "B$1" and "余额$-1" leave the tokenizer with the start of the row
        // offset glued to the name: the name ends at the first "$".
        const std::size_t dollar = token.text.find('$');
        out.text.assign(token.text.substr(0, dollar));
        out.bracketed = false;
        out.lastToken = j;
        out.textEnd = token.offset + out.text.size();
        return !out.text.empty();
    }

    // The row offset that follows a column name without a space: "$1", "$-1"
    // (doc 04 section 2.4). *delta* counts rows up: -1 for "$1", +1 for "$-1".
    bool readOffset(const ColumnName& name, int& delta, std::size_t& lastToken) const
    {
        std::size_t p = name.textEnd;
        if (p >= source_.size() || source_[p] != '$') {
            return false;
        }
        ++p;
        const bool negative = p < source_.size() && source_[p] == '-';
        if (negative) {
            ++p;
        }
        const std::size_t digitsStart = p;
        while (p < source_.size() && isDigit(source_[p])) {
            ++p;
        }
        // "B$x", "B$1x": that is an identifier, not an offset.
        if (p == digitsStart || (p < source_.size() && isIdentifierChar(source_[p]))) {
            return false;
        }
        const auto value = parseDigits(source_.substr(digitsStart, p - digitsStart));
        if (!value || *value > kMaxRowDelta) {
            return false;
        }
        // The name's own token must end inside the offset, never before it:
        // "B $1" has a space, which separates the two.
        const Token& last = tokens_[name.lastToken];
        if (last.offset + last.text.size() > p) {
            return false;
        }
        delta = negative ? static_cast<int>(*value) : -static_cast<int>(*value);
        lastToken = name.lastToken;
        while (lastToken + 1 < tokens_.size() && tokens_[lastToken + 1].offset < p) {
            ++lastToken;
        }
        return true;
    }

    // Which column *name* names in *grid*, or none when it names none.
    // Letters come first, so that "B" is column B even where a column is
    // titled "B"; a bare title has to be spellable without brackets.
    std::optional<ResolvedColumn> resolveColumn(const core::Grid* grid, int qualifiers, const ColumnName& name)
    {
        if (grid == nullptr || name.text.empty()) {
            return std::nullopt; // no column is titled "" — one without a title goes by its letter
        }
        if (!name.bracketed) {
            if (const auto index = parseColumnLetters(name.text); index.has_value()) {
                if (*index >= grid->colCount()) {
                    return std::nullopt; // a letter beyond the last column is an ordinary identifier
                }
                return ResolvedColumn{colIdAt(grid, *index), false};
            }
            if (qualifiers > 0) {
                return std::nullopt; // another table's columns are named by letter or in brackets
            }
            if (FormulaCompiler::titleNeedsBrackets(name.text, globals())) {
                return std::nullopt; // "Date", "2026 单价": only "[…]" spells this title
            }
        }
        core::EntityId found = core::kInvalidId;
        int matches = 0;
        for (int c = 0; c < grid->colCount(); ++c) {
            if (columnTitleOf(*grid, c) == name.text) {
                found = grid->colIdAt(c);
                ++matches;
            }
        }
        if (matches == 0) {
            return std::nullopt;
        }
        if (matches > 1) {
            // "[单价]" cannot tell the columns apart either: only a letter can.
            ambiguous_ = name.text;
        }
        return ResolvedColumn{found, true};
    }

    const std::vector<std::string>& globals() const
    {
        static const std::vector<std::string> kEmpty;
        return env_.globalNames != nullptr ? *env_.globalNames : kEmpty;
    }

    // Parses the reference starting at *i*. Returns the number of tokens it
    // covers, or 0 when the tokens are plain JavaScript.
    int parseReference(std::size_t i, RefSlot& out)
    {
        const Token& token = tokens_[i];

        // [Sheet::][Table::] then the reference.
        std::size_t j = i;
        std::string first;
        std::string second;
        int qualifiers = 0;
        if (isNameToken(token) && j + 1 < tokens_.size() && tokens_[j + 1].is("::")) {
            first = nameOf(token);
            j += 2;
            qualifiers = 1;
            if (j + 1 < tokens_.size() && isNameToken(tokens_[j]) && tokens_[j + 1].is("::")) {
                second = nameOf(tokens_[j]);
                j += 2;
                qualifiers = 2;
            }
        }

        // A cell, or the rectangle between two cells: B2, B2:C5, 税率表::B2.
        if (tokens_[j].type == TokenType::Ident) {
            if (const auto start = parseCellName(tokens_[j].text); start.has_value()) {
                const bool pair = j + 2 < tokens_.size() && tokens_[j + 1].is(":") && colonSeparatesRange(j + 1)
                    && tokens_[j + 2].type == TokenType::Ident;
                const auto end = pair ? parseCellName(tokens_[j + 2].text) : std::nullopt;
                core::Grid* grid = referenceGrid(first, second, qualifiers);
                RefSlot ref;
                ref.kind = end.has_value() ? RefSlot::Kind::RangeAbs : RefSlot::Kind::CellAbs;
                ref.explicitTable = qualifiers > 0;
                ref.tableId = grid != nullptr ? grid->id() : core::kInvalidId;
                ref.rowId = rowIdAt(grid, start->row);
                ref.colId = colIdAt(grid, start->col);
                if (end.has_value()) {
                    ref.startRowId = ref.rowId;
                    ref.startColId = ref.colId;
                    ref.endRowId = rowIdAt(grid, end->row);
                    ref.endColId = colIdAt(grid, end->col);
                }
                out = std::move(ref);
                return static_cast<int>(j - i) + (end.has_value() ? 3 : 1);
            }
        }

        // A column of the formula's own table, so many rows up or down; or
        // whole columns: 单价, 余额$1, B:B, 销售表::[金额].
        ColumnName name;
        if (!readColumnName(j, name)) {
            return 0;
        }
        int delta = 0;
        std::size_t last = name.lastToken;
        const bool hasOffset = readOffset(name, delta, last);
        // A "$" inside the name's token that is no offset ("B$x") makes the
        // whole token an identifier.
        if (!hasOffset && tokens_[name.lastToken].text.find('$') != std::string::npos) {
            return 0;
        }

        core::Grid* grid = referenceGrid(first, second, qualifiers);
        // A row offset is relative to the row being computed, which only the
        // formula's own table has.
        if (hasOffset && qualifiers > 0) {
            return 0;
        }
        const auto column = resolveColumn(grid, qualifiers, name);
        if (!column.has_value()) {
            return 0;
        }

        if (!hasOffset && last + 2 < tokens_.size() && tokens_[last + 1].is(":") && colonSeparatesRange(last + 1)) {
            ColumnName endName;
            if (readColumnName(last + 2, endName)) {
                int endDelta = 0;
                std::size_t endLast = endName.lastToken;
                const bool endOffset = readOffset(endName, endDelta, endLast);
                const bool endGlued = tokens_[endName.lastToken].text.find('$') != std::string::npos;
                std::optional<ResolvedColumn> endColumn;
                if (!endOffset && !endGlued) {
                    endColumn = resolveColumn(grid, qualifiers, endName);
                }
                if (endColumn.has_value()) {
                    RefSlot ref;
                    ref.kind = RefSlot::Kind::ColRange;
                    ref.explicitTable = qualifiers > 0;
                    ref.tableId = grid != nullptr ? grid->id() : core::kInvalidId;
                    ref.startColId = column->colId;
                    ref.endColId = endColumn->colId;
                    ref.useHeaderName = column->byTitle;
                    out = std::move(ref);
                    return static_cast<int>(endName.lastToken - i) + 1;
                }
            }
        }

        RefSlot ref;
        if (qualifiers > 0) {
            // Another table has no "current row": its column is a whole-column area.
            ref.kind = RefSlot::Kind::ColRange;
            ref.explicitTable = true;
            ref.tableId = grid != nullptr ? grid->id() : core::kInvalidId;
            ref.startColId = column->colId;
            ref.endColId = column->colId;
            ref.useHeaderName = column->byTitle;
        } else {
            ref.kind = RefSlot::Kind::ColRel;
            ref.tableId = env_.where.tableId;
            ref.colId = column->colId;
            ref.rowDelta = delta;
            ref.useHeaderName = column->byTitle;
        }
        out = std::move(ref);
        return static_cast<int>(last - i) + 1;
    }

    // ALL(B:B): a whole-column reference that keeps the header and footer rows.
    bool tryAll(std::size_t i, std::size_t& end)
    {
        const Token& token = tokens_[i];
        if (token.text != "ALL" || isDeclared(token.text) || isAfterDot(i) || i + 1 >= tokens_.size()
            || !tokens_[i + 1].is("(")) {
            return false;
        }
        RefSlot ref;
        const int used = parseReference(i + 2, ref);
        const std::size_t close = i + 2 + static_cast<std::size_t>(used);
        if (used == 0 || ref.kind != RefSlot::Kind::ColRange || close >= tokens_.size() || !tokens_[close].is(")")) {
            return false;
        }
        ref.includeBands = true;
        ref.slot = static_cast<int>(ir_->refs.size());
        copyUpTo(token.offset);
        out_ += "__R(";
        out_ += std::to_string(ref.slot);
        out_ += ')';
        copied_ = endOf(tokens_[close]);
        spans_.push_back(PillSpan{token.offset, copied_ - token.offset, ref.slot});
        ir_->refs.push_back(std::move(ref));
        end = close + 1;
        noteValue(contexts_.back());
        return true;
    }

    // IFERROR(A1/B1, x): the arguments become thunks, see FormulaCompiler::executable.
    bool tryThunkedCall(std::size_t i, bool& pendingThunk)
    {
        const Token& token = tokens_[i];
        static constexpr std::string_view kNames[]{"IFERROR", "IFERR", "ISERROR", "ISERR", "IFNA", "ISNA"};
        if (!contains(kNames, token.text) || isDeclared(token.text) || isAfterDot(i) || !isFollowedByCall(i)) {
            return false;
        }
        replace(token, std::string(token.text) + "__T1");
        pendingThunk = true;
        return true;
    }

    // Whether the "{" at *index* opens an object literal rather than a block.
    bool startsObjectAfter(std::size_t index) const
    {
        if (index == 0) {
            return false;
        }
        const Token& prev = tokens_[index - 1];
        if (prev.is(":")) {
            return colonKind_ == ColonKind::Key || colonKind_ == ColonKind::Ternary;
        }
        if (prev.type == TokenType::Ident) {
            static constexpr std::string_view kWords[]{"return", "typeof", "case", "in", "of", "instanceof",
                "new", "delete", "void", "throw", "yield", "await"};
            return contains(kWords, prev.text);
        }
        if (prev.type != TokenType::Punct) {
            return false;
        }
        static constexpr std::string_view kStatementEnds[]{")", "]", "}", ";", "=>", "++", "--"};
        return !contains(kStatementEnds, prev.text);
    }

    void emit(const Token& token, std::size_t index, bool& pendingThunk)
    {
        if (token.is("(")) {
            // Kept open until the matching ")" below; thunks are marked at
            // the separators.
            contexts_.push_back(Context{Context::Kind::Paren});
            if (pendingThunk) {
                contexts_.back().thunked = true;
                pendingThunk = false;
            }
        } else if (contexts_.back().thunked && token.is(",")) {
            replace(token, "__T2,");
            return;
        } else if (contexts_.back().thunked && token.is(")")) {
            replace(token, "__T3)");
            contexts_.pop_back();
            noteValue(contexts_.back());
            return;
        }

        copyUpTo(endOf(token));

        if (token.is("{")) {
            const bool object = startsObjectAfter(index);
            Context context;
            context.kind = object ? Context::Kind::Object : Context::Kind::Block;
            context.statementStart = true;
            context.keyPosition = object;
            contexts_.push_back(context);
            return;
        }
        if (token.is("}")) {
            const bool hole = contexts_.back().templateHole;
            if (contexts_.size() > 1) {
                contexts_.pop_back();
            }
            if (hole) {
                noteValue(contexts_.back());
            } else if (contexts_.back().kind == Context::Kind::Block) {
                contexts_.back().statementStart = true;
            }
            return;
        }
        if (token.is("[")) {
            contexts_.push_back(Context{Context::Kind::Bracket});
            return;
        }
        if (token.is("${")) {
            Context hole{Context::Kind::Paren};
            hole.templateHole = true;
            contexts_.push_back(hole);
            return;
        }
        if (token.is(")") || token.is("]")) {
            if (contexts_.size() > 1) {
                contexts_.pop_back();
            }
            noteValue(contexts_.back());
            return;
        }

        Context& context = contexts_.back();
        noteValue(context);
        if (token.is(";")) {
            if (context.kind == Context::Kind::Block) {
                context.statementStart = true;
            }
            colonKind_ = ColonKind::None;
        } else if (token.is(",")) {
            if (context.kind == Context::Kind::Object) {
                context.keyPosition = true;
            }
        } else if (token.is(":")) {
            if (context.casePending) {
                context.casePending = false;
                colonKind_ = ColonKind::Case;
            } else if (context.ternaries > 0) {
                --context.ternaries;
                colonKind_ = ColonKind::Ternary;
            } else {
                colonKind_ = context.kind == Context::Kind::Object ? ColonKind::Key : ColonKind::Label;
            }
        } else if (token.is("?")) {
            ++context.ternaries;
        } else if (token.type == TokenType::Ident) {
            if (token.text == "case") {
                context.casePending = true;
            } else if (token.text == "else" || token.text == "do" || token.text == "try" || token.text == "finally") {
                context.statementStart = true;
            } else if (isFollowedByCall(index) && !isDeclared(token.text)) {
                noteCall(index);
            }
        }
    }

public:
    // The title that named more than one column, if any did.
    std::string ambiguous_;

private:
    std::string_view source_;
    const std::vector<Token>& tokens_;
    const FormulaCompiler::Environment& env_;
    const std::unordered_set<std::string>& declared_;
    std::vector<Context> contexts_;
    FormulaIr* ir_ = nullptr;
    std::string out_;
    std::size_t copied_ = 0;
    ColonKind colonKind_ = ColonKind::None;
    std::vector<PillSpan> spans_;
};

} // namespace

// ---------------------------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------------------------

CompileResult FormulaCompiler::compile(std::string_view source, const Environment& env)
{
    CompileResult result;
    if (core::trim(source).empty()) {
        result.error = "公式为空";
        return result;
    }
    // The placeholders and thunk markers must stay unambiguous.
    for (const std::string_view reserved : {"__C(", "__R(", "__T1", "__T2", "__T3"}) {
        if (const std::size_t hit = source.find(reserved); hit != kNpos) {
            result.error = "公式不能使用保留名称 __C、__R、__T1、__T2、__T3";
            result.errorOffset = hit;
            return result;
        }
    }

    std::vector<Token> tokens;
    std::string lexicalError;
    if (!JsTokenizer::tokenize(source, tokens, &lexicalError)) {
        result.error = "词法错误: " + lexicalError;
        return result;
    }
    if (tokens.empty()) {
        result.error = "公式为空";
        return result;
    }

    FormulaIr ir;
    if (tokens.front().is("{") && tokens.back().is("}")) {
        // A block only when the braces enclose the whole source.
        int depth = 0;
        std::size_t close = kNpos;
        for (std::size_t i = 0; i < tokens.size(); ++i) {
            if (tokens[i].is("{")) {
                ++depth;
            } else if (tokens[i].is("}") && --depth == 0) {
                close = i;
                break;
            }
        }
        ir.blockMode = close == tokens.size() - 1;
    } else if (tokens.front().type == TokenType::Ident && isStatementKeyword(tokens.front().text)) {
        ir.blockMode = true;
    }

    DeclarationCollector collector;
    collector.collect(tokens);
    Transpiler transpiler(source, tokens, env, collector.names());
    transpiler.run(ir);
    if (!transpiler.ambiguous_.empty()) {
        result.error = "列名“" + transpiler.ambiguous_ + "”在本表中不唯一，请改用列字母引用";
        return result;
    }

    result.ir = std::move(ir);
    result.sourceSpans = transpiler.spans();
    result.ok = true;
    return result;
}

std::string FormulaCompiler::executable(const FormulaIr& ir)
{
    std::string text = ir.text;
    static constexpr std::pair<std::string_view, std::string_view> kThunks[]{
        {"IFERROR__T1", "__iferror(() =>"}, {"IFERR__T1", "__iferr(() =>"}, {"ISERROR__T1", "__iserror(() =>"},
        {"ISERR__T1", "__iserr(() =>"}, {"IFNA__T1", "__ifna(() =>"}, {"ISNA__T1", "__isna(() =>"}};
    for (const auto& [marker, code] : kThunks) {
        text = core::replaceAll(std::move(text), marker, code);
    }
    text = core::replaceAll(std::move(text), "__T2,", "), () => (");
    return core::replaceAll(std::move(text), "__T3)", "))");
}

std::optional<ReferenceBounds> FormulaCompiler::resolveReference(const core::DocumentModel& document, const RefSlot& ref,
    const Location& where)
{
    const core::Grid* grid = document.gridById(ref.tableId);
    return grid != nullptr ? resolveReference(*grid, ref, where.rowPos) : std::nullopt;
}

std::optional<ReferenceBounds> FormulaCompiler::resolveReference(const core::Grid& grid, const RefSlot& ref, int formulaRow)
{
    ReferenceBounds bounds;
    bounds.grid = &grid;
    // A relative reference needs a data row to count from; without one (the
    // first row of an empty selection, a band row) the first data row serves.
    const int base = grid.isBodyRow(formulaRow) ? formulaRow : grid.firstBodyRow();

    switch (ref.kind) {
    case RefSlot::Kind::ColRel: {
        const int col = grid.colPos(ref.colId);
        if (col < 0) {
            return std::nullopt;
        }
        bounds.col1 = col;
        bounds.col2 = col;
        const int target = base + ref.rowDelta;
        if (target < grid.firstBodyRow() || target >= grid.firstBodyRow() + grid.bodyRowCount()) {
            bounds.row1 = 1; // past the first or last data row: an empty reference, read as null
            bounds.row2 = 0;
            return bounds;
        }
        bounds.row1 = target;
        bounds.row2 = target;
        return bounds;
    }
    case RefSlot::Kind::CellAbs: {
        const int row = grid.rowPos(ref.rowId);
        const int col = grid.colPos(ref.colId);
        if (row < 0 || col < 0) {
            return std::nullopt;
        }
        bounds.row1 = bounds.row2 = row;
        bounds.col1 = bounds.col2 = col;
        return bounds;
    }
    case RefSlot::Kind::RangeAbs: {
        const int r1 = grid.rowPos(ref.startRowId);
        const int r2 = grid.rowPos(ref.endRowId);
        const int c1 = grid.colPos(ref.startColId);
        const int c2 = grid.colPos(ref.endColId);
        if (r1 < 0 || r2 < 0 || c1 < 0 || c2 < 0) {
            return std::nullopt;
        }
        bounds.row1 = std::min(r1, r2);
        bounds.row2 = std::max(r1, r2);
        bounds.col1 = std::min(c1, c2);
        bounds.col2 = std::max(c1, c2);
        return bounds;
    }
    case RefSlot::Kind::ColRange: {
        const int c1 = grid.colPos(ref.startColId);
        const int c2 = grid.colPos(ref.endColId);
        if (c1 < 0 || c2 < 0) {
            return std::nullopt;
        }
        bounds.col1 = std::min(c1, c2);
        bounds.col2 = std::max(c1, c2);
        bounds.row1 = ref.includeBands ? 0 : grid.headerRows();
        bounds.row2 = ref.includeBands ? grid.rowCount() - 1 : grid.rowCount() - grid.footerRows() - 1;
        return bounds;
    }
    }
    return std::nullopt;
}

bool FormulaCompiler::needsQuoting(std::string_view name)
{
    if (name.empty() || isReservedWord(name)) {
        return true;
    }
    const auto lead = static_cast<unsigned char>(name.front());
    const bool identifierStart = isAsciiLetter(name.front()) || name.front() == '_' || lead >= 0x80;
    if (!identifierStart) {
        return true;
    }
    for (const char c : name) {
        const auto raw = static_cast<unsigned char>(c);
        const bool identifierPart = isAsciiLetter(c) || isDigit(c) || c == '_' || c == '$' || raw >= 0x80;
        if (!identifierPart) {
            return true;
        }
    }
    return false;
}

bool FormulaCompiler::titleNeedsBrackets(std::string_view title, const std::vector<std::string>& globalNames)
{
    if (title.empty()) {
        return true;
    }
    // An identifier without "$", which the grammar reads as the start of a
    // row offset.
    const auto lead = static_cast<unsigned char>(title.front());
    if (!(isAsciiLetter(title.front()) || title.front() == '_' || lead >= 0x80)) {
        return true;
    }
    for (const char c : title) {
        const auto raw = static_cast<unsigned char>(c);
        if (!(isAsciiLetter(c) || isDigit(c) || c == '_' || raw >= 0x80)) {
            return true;
        }
    }
    if (isReservedWord(title)) {
        return true;
    }
    // "A1" is a cell; the column of that title has to be bracketed.
    if (parseCellName(title).has_value()) {
        return true;
    }
    return std::find(globalNames.begin(), globalNames.end(), title) != globalNames.end();
}

namespace {

std::string quotedName(std::string_view name)
{
    if (!FormulaCompiler::needsQuoting(name)) {
        return std::string(name);
    }
    std::string out = "'";
    for (const char c : name) {
        if (c == '\'' || c == '\\') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

// "[Sheet::][Table::]" whenever the reader needs it to find the table.
std::string tablePrefix(const core::DocumentModel& document, const core::Grid& grid, const Location& where, bool explicitTable)
{
    if (!explicitTable && grid.id() == where.tableId) {
        return {};
    }
    std::string prefix;
    const core::Sheet* sheet = document.sheetOfObject(grid.id());
    const core::Sheet* own = document.sheetOfObject(where.tableId);
    if (sheet != nullptr && (own == nullptr || sheet->id != own->id)) {
        prefix = quotedName(sheet->name) + "::";
    }
    prefix += quotedName(grid.name()) + "::";
    return prefix;
}

// "$1" for the row above, "$-1" for the row below; nothing for this row.
std::string offsetText(int rowDelta)
{
    if (rowDelta == 0) {
        return {};
    }
    return rowDelta < 0 ? "$" + std::to_string(-static_cast<std::int64_t>(rowDelta))
                        : "$-" + std::to_string(rowDelta);
}

// How a column of *table* is named: its title when it was named by it and
// still has one, else its letter.
std::string columnText(const core::Table& table, int colPos, bool byTitle, const std::vector<std::string>& globalNames)
{
    if (byTitle) {
        const std::string title = table.columnTitle(colPos);
        if (!title.empty()) {
            return FormulaCompiler::titleNeedsBrackets(title, globalNames) ? "[" + title + "]" : title;
        }
    }
    return core::columnLabel(colPos);
}

// A reference with every id resolved; "#REF!" when an anchor is gone.
std::string renderReference(const core::DocumentModel& document, const RefSlot& ref, const Location& where,
    const std::vector<std::string>& globalNames)
{
    const auto bounds = FormulaCompiler::resolveReference(document, ref, where);
    if (!bounds.has_value()) {
        return "#REF!";
    }
    const core::Grid& grid = *bounds->grid;

    switch (ref.kind) {
    case RefSlot::Kind::ColRel: {
        const auto* table = dynamic_cast<const core::Table*>(&grid);
        if (table == nullptr) {
            return "#REF!";
        }
        return columnText(*table, bounds->col1, ref.useHeaderName, globalNames) + offsetText(ref.rowDelta);
    }
    case RefSlot::Kind::CellAbs: {
        const std::string prefix = tablePrefix(document, grid, where, ref.explicitTable);
        return prefix + core::columnLabel(bounds->col1) + std::to_string(bounds->row1);
    }
    case RefSlot::Kind::RangeAbs: {
        const std::string prefix = tablePrefix(document, grid, where, ref.explicitTable);
        return prefix + core::columnLabel(bounds->col1) + std::to_string(bounds->row1) + ":"
            + core::columnLabel(bounds->col2) + std::to_string(bounds->row2);
    }
    case RefSlot::Kind::ColRange: {
        const std::string prefix = tablePrefix(document, grid, where, ref.explicitTable);
        std::string text;
        if (ref.useHeaderName) {
            // A title of another table is bracketed, as it was written.
            const bool own = grid.id() == where.tableId;
            const auto titleOf = [&](int colPos) {
                const std::string title = columnTitleOf(grid, colPos);
                if (title.empty()) {
                    return core::columnLabel(colPos);
                }
                return !own || FormulaCompiler::titleNeedsBrackets(title, globalNames) ? "[" + title + "]" : title;
            };
            // One column of another table is spelled "[title]"; bare, a
            // title of the formula's own table would be read as one value.
            const bool single = bounds->col1 == bounds->col2 && !own && !columnTitleOf(grid, bounds->col1).empty();
            text = single ? titleOf(bounds->col1) : titleOf(bounds->col1) + ":" + titleOf(bounds->col2);
        } else {
            text = core::columnLabel(bounds->col1) + ":" + core::columnLabel(bounds->col2);
        }
        return ref.includeBands ? "ALL(" + prefix + text + ")" : prefix + text;
    }
    }
    return "#REF!";
}

} // namespace

std::vector<PillSpan> FormulaCompiler::pillSpans(const core::DocumentModel& document, const FormulaIr& ir,
    const Location& where, std::string* renderedText)
{
    return pillSpans(document, ir, where, {}, renderedText);
}

std::vector<PillSpan> FormulaCompiler::pillSpans(const core::DocumentModel& document, const FormulaIr& ir,
    const Location& where, const std::vector<std::string>& globalNames, std::string* renderedText)
{
    // Thunk markers vanish; the user sees IFERROR(…) again.
    std::string text = core::replaceAll(ir.text, "__T1", "");
    text = core::replaceAll(std::move(text), "__T2,", ",");
    text = core::replaceAll(std::move(text), "__T3)", ")");

    std::string out;
    std::vector<PillSpan> spans;
    std::size_t pos = 0;
    while (true) {
        const std::size_t hit = text.find("__", pos);
        if (hit == kNpos) {
            break;
        }
        const bool placeholder = hit + 3 < text.size() && (text[hit + 2] == 'C' || text[hit + 2] == 'R') && text[hit + 3] == '(';
        std::size_t digitsEnd = hit + 4;
        while (digitsEnd < text.size() && text[digitsEnd] >= '0' && text[digitsEnd] <= '9') {
            ++digitsEnd;
        }
        int slot = -1;
        if (placeholder && digitsEnd < text.size() && text[digitsEnd] == ')') {
            std::from_chars(text.data() + hit + 4, text.data() + digitsEnd, slot);
        }
        if (slot < 0 || slot >= static_cast<int>(ir.refs.size())) {
            // Not one of ours: keep it and continue after the underscores.
            out.append(text, pos, hit + 2 - pos);
            pos = hit + 2;
            continue;
        }
        out.append(text, pos, hit - pos);
        const std::string label = renderReference(document, ir.refs[static_cast<std::size_t>(slot)], where, globalNames);
        spans.push_back(PillSpan{out.size(), label.size(), slot});
        out += label;
        pos = digitsEnd + 1;
    }
    out.append(text, pos, kNpos);
    if (renderedText != nullptr) {
        *renderedText = out;
    }
    return spans;
}

std::string FormulaCompiler::referenceText(const core::DocumentModel& document, const Location& where,
    core::EntityId gridId, const CellRect& rect, bool explicitTable)
{
    const core::Grid* grid = document.gridById(gridId);
    if (grid == nullptr || rect.row1 < 0 || rect.col1 < 0 || rect.row2 < rect.row1 || rect.col2 < rect.col1
        || rect.col2 >= grid->colCount()
        || (!rect.wholeColumns && rect.row2 >= grid->rowCount())) {
        return {};
    }
    RefSlot ref;
    ref.tableId = gridId;
    ref.explicitTable = explicitTable;
    if (rect.wholeColumns) {
        ref.kind = RefSlot::Kind::ColRange;
        ref.startColId = grid->colIdAt(rect.col1);
        ref.endColId = grid->colIdAt(rect.col2);
        // A column with a title goes by it, as the relative reference to a
        // column of the formula's own table does — but only where the
        // brackets are allowed to stand: in front of another table's name.
        const bool named = explicitTable || gridId != where.tableId;
        if (named && rect.col1 == rect.col2) {
            ref.useHeaderName = !columnTitleOf(*grid, rect.col1).empty();
        }
    } else {
        ref.rowId = grid->rowIdAt(rect.row1);
        ref.colId = grid->colIdAt(rect.col1);
        if (rect.row1 == rect.row2 && rect.col1 == rect.col2) {
            ref.kind = RefSlot::Kind::CellAbs;
        } else {
            ref.kind = RefSlot::Kind::RangeAbs;
            ref.startRowId = ref.rowId;
            ref.startColId = ref.colId;
            ref.endRowId = grid->rowIdAt(rect.row2);
            ref.endColId = grid->colIdAt(rect.col2);
        }
    }
    return renderReference(document, ref, where, {});
}

std::string FormulaCompiler::columnReferenceText(const core::DocumentModel& document, const Location& where, int colPos,
    int rowDelta, const std::vector<std::string>& globalNames)
{
    const auto* table = document.tableById(where.tableId);
    if (table == nullptr || colPos < 0 || colPos >= table->colCount()) {
        return {};
    }
    return columnText(*table, colPos, true, globalNames) + offsetText(rowDelta);
}

std::string FormulaCompiler::renderSource(const core::DocumentModel& document, const FormulaIr& ir, const Location& where,
    const std::vector<std::string>& globalNames)
{
    std::string text;
    pillSpans(document, ir, where, globalNames, &text);
    return text;
}

FormulaIr FormulaCompiler::shifted(const core::DocumentModel& document, const FormulaIr& ir, const core::ColumnKey& from,
    const core::ColumnKey& to)
{
    FormulaIr out = ir;
    const auto* source = document.tableById(from.tableId);
    const auto* target = document.tableById(to.tableId);
    const int fromPos = source != nullptr ? source->colPos(from.colId) : -1;
    const int toPos = target != nullptr ? target->colPos(to.colId) : -1;

    // A column of the formula's own table moves with the formula: read row
    // by row (B, B$1) or as a whole (B:B). A cell named by its coordinates,
    // and anything of another table, stays where it is.
    const auto ownColumn = [&from](const RefSlot& ref) {
        return ref.tableId == from.tableId
            && (ref.kind == RefSlot::Kind::ColRel || (ref.kind == RefSlot::Kind::ColRange && !ref.explicitTable));
    };
    const auto shifted = [&](core::EntityId colId) {
        if (colId == core::kInvalidId || source == nullptr || target == nullptr || source->colPos(colId) < 0) {
            return core::kInvalidId;
        }
        const int position = source->colPos(colId) + (toPos - fromPos);
        return position >= 0 && position < target->colCount() ? target->colIdAt(position) : core::kInvalidId;
    };
    for (auto& ref : out.refs) {
        if (!ownColumn(ref)) {
            continue;
        }
        ref.tableId = to.tableId;
        if (source == nullptr || target == nullptr || fromPos < 0 || toPos < 0) {
            ref.colId = core::kInvalidId;
            ref.startColId = core::kInvalidId;
            ref.endColId = core::kInvalidId;
            continue;
        }
        if (ref.kind == RefSlot::Kind::ColRel) {
            ref.colId = shifted(ref.colId);
        } else {
            ref.startColId = shifted(ref.startColId);
            ref.endColId = shifted(ref.endColId);
        }
    }
    return out;
}

FormulaIr FormulaCompiler::translated(const FormulaIr& ir, const std::function<core::EntityId(core::EntityId)>& map)
{
    FormulaIr out = ir;
    for (auto& ref : out.refs) {
        const core::EntityId table = map(ref.tableId);
        if (table == ref.tableId) {
            continue; // the table was not copied: the reference stays where it is
        }
        ref.tableId = table;
        ref.rowId = map(ref.rowId);
        ref.colId = map(ref.colId);
        ref.startRowId = map(ref.startRowId);
        ref.startColId = map(ref.startColId);
        ref.endRowId = map(ref.endRowId);
        ref.endColId = map(ref.endColId);
    }
    return out;
}

} // namespace ousia::formula
