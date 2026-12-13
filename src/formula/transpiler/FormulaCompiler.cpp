#include "formula/transpiler/FormulaCompiler.h"

#include "core/model/Document.h"
#include "core/model/Grid.h"
#include "core/model/Table.h"
#include "core/util/ColumnLabel.h"
#include "core/util/Text.h"
#include "formula/lexer/JsTokenizer.h"

#include <algorithm>
#include <charconv>
#include <unordered_set>
#include <utility>

namespace ousia::formula {

namespace {

constexpr std::size_t kNpos = std::string::npos;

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

std::optional<std::int64_t> parseDigits(std::string_view digits)
{
    if (digits.empty() || digits.size() > 9) {
        return std::nullopt;
    }
    std::int64_t value = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        value = value * 10 + (c - '0');
    }
    return value;
}

// A cell coordinate as JavaScript sees it: one identifier such as "$A$1", "B12", "ab3".
struct Coord {
    int col = -1;
    std::int64_t row = -1; // 1-based
    bool lockCol = false;
    bool lockRow = false;
};

std::optional<Coord> parseCellPattern(std::string_view text)
{
    std::size_t i = 0;
    Coord coord;
    if (i < text.size() && text[i] == '$') {
        coord.lockCol = true;
        ++i;
    }
    const std::size_t lettersStart = i;
    while (i < text.size() && isAsciiLetter(text[i])) {
        ++i;
    }
    const std::string_view letters = text.substr(lettersStart, i - lettersStart);
    if (letters.empty() || letters.size() > 4) {
        return std::nullopt;
    }
    if (i < text.size() && text[i] == '$') {
        coord.lockRow = true;
        ++i;
    }
    const auto row = parseDigits(text.substr(i));
    const auto col = core::columnIndex(letters);
    if (!row || !col || *row < 1) {
        return std::nullopt;
    }
    coord.col = *col;
    coord.row = *row;
    return coord;
}

// A bare column letter run such as "B" or "AA".
std::optional<int> parseColumnPattern(std::string_view text)
{
    if (text.empty() || text.size() > 3) {
        return std::nullopt;
    }
    for (const char c : text) {
        if (!isAsciiLetter(c)) {
            return std::nullopt;
        }
    }
    return core::columnIndex(text);
}

std::optional<std::int64_t> parseRowNumber(const Token& token)
{
    return token.type == TokenType::Number ? parseDigits(token.text) : std::nullopt;
}

// Collects every identifier a formula declares anywhere (locals, parameters,
// catch bindings, class and function names). A declared identifier is never
// read as a cell reference, whatever block it was declared in: treating the
// names flat keeps the rule predictable, and the only cost is that a formula
// which shadows a cell name in an inner block cannot also use that name for
// the cell in an outer block.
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
        std::size_t rangeColon = kNpos; // a ":" already consumed inside a range
        bool pendingThunk = false;      // the next "," / ")" belong to a thunked call

        for (std::size_t i = 0; i < tokens_.size(); ++i) {
            const Token& token = tokens_[i];
            if (token.type == TokenType::Ident && tryAll(i)) {
                i += 5;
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
                    copyUpTo(token.offset);
                    out_ += ref.isSingleCell() ? "__C(" : "__R(";
                    out_ += std::to_string(ref.slot);
                    out_ += ')';
                    const std::size_t last = i + static_cast<std::size_t>(used) - 1;
                    copied_ = endOf(tokens_[last]);
                    spans_.push_back(PillSpan{token.offset, copied_ - token.offset, ref.slot});
                    ir_->refs.push_back(std::move(ref));
                    if (used == 3) {
                        rangeColon = i + 1;
                    }
                    i += static_cast<std::size_t>(used) - 1;
                    noteValue(contexts_.back());
                    continue;
                }
            }
            emit(token, i, rangeColon, pendingThunk);
        }
        copyUpTo(source_.size());
        ir.text = std::move(out_);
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

    enum class ColonKind { None, Range, Case, Ternary, Label, Key };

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
        if (token.type != TokenType::Ident && token.type != TokenType::Number && token.type != TokenType::String && !token.is("@")) {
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

    // Index just past the "]" matching the "[" at *open*; 0 when malformed.
    std::size_t readBracketed(std::size_t open, std::string& title) const
    {
        if (open >= tokens_.size() || !tokens_[open].is("[")) {
            return 0;
        }
        int depth = 0;
        for (std::size_t k = open; k < tokens_.size(); ++k) {
            if (tokens_[k].is("[")) {
                ++depth;
            } else if (tokens_[k].is("]") && --depth == 0) {
                const std::size_t start = endOf(tokens_[open]);
                title = std::string(source_.substr(start, tokens_[k].offset - start));
                return k + 1;
            }
        }
        return 0;
    }

    core::EntityId rowIdAt(const core::Grid* grid, std::int64_t row) const
    {
        if (grid == nullptr || row < 1) {
            return core::kInvalidId;
        }
        // A query table numbers its rows by position, also the ones its
        // query has not produced yet.
        if (grid->isQueryTable()) {
            return static_cast<core::EntityId>(row);
        }
        return grid->rowIdAt(static_cast<int>(row - 1));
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

    // Parses the reference starting at *i*. Returns the number of tokens it
    // covers, or 0 when the tokens are plain JavaScript.
    int parseReference(std::size_t i, RefSlot& out) const
    {
        const Token& token = tokens_[i];

        // @[title]: the formula's own row in the titled column.
        if (token.is("@")) {
            std::string title;
            const std::size_t past = readBracketed(i + 1, title);
            if (past == 0) {
                return 0;
            }
            out.kind = RefSlot::Kind::TitleCell;
            out.tableId = env_.where.tableId;
            out.title = std::move(title);
            return static_cast<int>(past - i);
        }

        // [Sheet::][Table::] tail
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

        const Token& head = tokens_[j];
        RefSlot ref;
        if (head.type == TokenType::Ident) {
            if (const auto start = parseCellPattern(head.text); start.has_value()) {
                const bool pair = j + 2 < tokens_.size() && tokens_[j + 1].is(":") && colonSeparatesRange(j + 1)
                    && tokens_[j + 2].type == TokenType::Ident;
                const auto end = pair ? parseCellPattern(tokens_[j + 2].text) : std::nullopt;
                core::Grid* grid = referenceGrid(first, second, qualifiers);
                ref.kind = end.has_value() ? RefSlot::Kind::Range : RefSlot::Kind::Cell;
                ref.explicitTable = qualifiers > 0;
                ref.tableId = grid != nullptr ? grid->id() : core::kInvalidId;
                ref.startRowId = rowIdAt(grid, start->row);
                ref.startColId = colIdAt(grid, start->col);
                ref.lockStartRow = start->lockRow;
                ref.lockStartCol = start->lockCol;
                if (end.has_value()) {
                    ref.endRowId = rowIdAt(grid, end->row);
                    ref.endColId = colIdAt(grid, end->col);
                    ref.lockEndRow = end->lockRow;
                    ref.lockEndCol = end->lockCol;
                }
                out = std::move(ref);
                return static_cast<int>(j - i) + (end.has_value() ? 3 : 1);
            }
            if (const auto startCol = parseColumnPattern(head.text); startCol.has_value()) {
                const auto endCol = j + 2 < tokens_.size() && tokens_[j + 1].is(":") && colonSeparatesRange(j + 1)
                    ? parseColumnPattern(tokens_[j + 2].text)
                    : std::nullopt;
                if (!endCol.has_value()) {
                    return 0;
                }
                core::Grid* grid = referenceGrid(first, second, qualifiers);
                ref.kind = RefSlot::Kind::ColRange;
                ref.explicitTable = qualifiers > 0;
                ref.tableId = grid != nullptr ? grid->id() : core::kInvalidId;
                ref.startColId = colIdAt(grid, *startCol);
                ref.endColId = colIdAt(grid, *endCol);
                out = std::move(ref);
                return static_cast<int>(j - i) + 3;
            }
            return 0;
        }

        if (head.type == TokenType::Number && qualifiers == 0) {
            const auto startRow = parseRowNumber(head);
            const bool pair = startRow.has_value() && j + 2 < tokens_.size() && tokens_[j + 1].is(":")
                && colonSeparatesRange(j + 1);
            const auto endRow = pair ? parseRowNumber(tokens_[j + 2]) : std::nullopt;
            if (!endRow.has_value()) {
                return 0;
            }
            core::Grid* grid = ownGrid();
            ref.kind = RefSlot::Kind::RowRange;
            ref.tableId = env_.where.tableId;
            ref.startRowId = rowIdAt(grid, *startRow);
            ref.endRowId = rowIdAt(grid, *endRow);
            out = std::move(ref);
            return 3;
        }

        if (qualifiers > 0 && head.is("[")) {
            std::string title;
            const std::size_t past = readBracketed(j, title);
            if (past == 0) {
                return 0;
            }
            core::Grid* grid = referenceGrid(first, second, qualifiers);
            ref.kind = RefSlot::Kind::TitleRange;
            ref.explicitTable = true;
            ref.tableId = grid != nullptr ? grid->id() : core::kInvalidId;
            ref.title = std::move(title);
            out = std::move(ref);
            return static_cast<int>(past - i);
        }
        return 0;
    }

    // ALL(B:B): a whole-column reference that keeps the header and footer rows.
    bool tryAll(std::size_t i)
    {
        const Token& token = tokens_[i];
        if (token.text != "ALL" || isDeclared(token.text) || isAfterDot(i) || i + 5 >= tokens_.size()
            || !tokens_[i + 1].is("(") || !tokens_[i + 3].is(":") || !tokens_[i + 5].is(")")) {
            return false;
        }
        const auto startCol = tokens_[i + 2].type == TokenType::Ident ? parseColumnPattern(tokens_[i + 2].text) : std::nullopt;
        const auto endCol = tokens_[i + 4].type == TokenType::Ident ? parseColumnPattern(tokens_[i + 4].text) : std::nullopt;
        if (!startCol.has_value() || !endCol.has_value()) {
            return false;
        }
        core::Grid* grid = ownGrid();
        RefSlot ref;
        ref.kind = RefSlot::Kind::ColRange;
        ref.includeBands = true;
        ref.tableId = env_.where.tableId;
        ref.slot = static_cast<int>(ir_->refs.size());
        ref.startColId = colIdAt(grid, *startCol);
        ref.endColId = colIdAt(grid, *endCol);
        copyUpTo(token.offset);
        out_ += "__R(";
        out_ += std::to_string(ref.slot);
        out_ += ')';
        copied_ = endOf(tokens_[i + 5]);
        spans_.push_back(PillSpan{token.offset, copied_ - token.offset, ref.slot});
        ir_->refs.push_back(std::move(ref));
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

    void emit(const Token& token, std::size_t index, std::size_t rangeColon, bool& pendingThunk)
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
            if (index == rangeColon) {
                colonKind_ = ColonKind::Range;
            } else if (context.casePending) {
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
    const int bodyEnd = grid.rowCount() - grid.footerRows() - 1;

    switch (ref.kind) {
    case RefSlot::Kind::Cell:
    case RefSlot::Kind::Range: {
        const int r1 = grid.rowPos(ref.startRowId);
        const int r2 = grid.rowPos(ref.endRowId);
        const int c1 = grid.colPos(ref.startColId);
        const int c2 = grid.colPos(ref.endColId);
        const bool single = ref.kind == RefSlot::Kind::Cell;
        if (r1 < 0 || c1 < 0 || (!single && (r2 < 0 || c2 < 0))) {
            return std::nullopt;
        }
        bounds.row1 = std::min(r1, single ? r1 : r2);
        bounds.row2 = std::max(r1, single ? r1 : r2);
        bounds.col1 = std::min(c1, single ? c1 : c2);
        bounds.col2 = std::max(c1, single ? c1 : c2);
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
        bounds.row2 = ref.includeBands ? grid.rowCount() - 1 : bodyEnd;
        return bounds;
    }
    case RefSlot::Kind::RowRange: {
        const int r1 = grid.rowPos(ref.startRowId);
        const int r2 = grid.rowPos(ref.endRowId);
        if (r1 < 0 || r2 < 0) {
            return std::nullopt;
        }
        bounds.row1 = std::min(r1, r2);
        bounds.row2 = std::max(r1, r2);
        bounds.col1 = 0;
        bounds.col2 = grid.colCount() - 1;
        return bounds;
    }
    case RefSlot::Kind::TitleCell:
    case RefSlot::Kind::TitleRange: {
        const int col = grid.colPos(grid.columnByTitle(ref.title));
        if (col < 0) {
            return std::nullopt;
        }
        bounds.col1 = col;
        bounds.col2 = col;
        if (ref.kind == RefSlot::Kind::TitleCell) {
            if (formulaRow < 0 || formulaRow >= grid.rowCount()) {
                return std::nullopt;
            }
            bounds.row1 = formulaRow;
            bounds.row2 = formulaRow;
        } else {
            bounds.row1 = grid.headerRows();
            bounds.row2 = bodyEnd;
        }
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
        const bool identifierPart = isAsciiLetter(c) || (c >= '0' && c <= '9') || c == '_' || c == '$' || raw >= 0x80;
        if (!identifierPart) {
            return true;
        }
    }
    return false;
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

std::string columnText(int col, bool locked)
{
    return (locked ? "$" : "") + core::columnLabel(col);
}

std::string rowText(int row, bool locked)
{
    return (locked ? "$" : "") + std::to_string(row + 1);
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

// A reference with every id resolved; "#REF!" when an anchor is gone.
std::string renderReference(const core::DocumentModel& document, const RefSlot& ref, const Location& where)
{
    const auto bounds = FormulaCompiler::resolveReference(document, ref, where);
    if (!bounds.has_value()) {
        return "#REF!";
    }
    const core::Grid& grid = *bounds->grid;
    const std::string prefix = tablePrefix(document, grid, where, ref.explicitTable);

    switch (ref.kind) {
    case RefSlot::Kind::Cell:
        return prefix + columnText(bounds->col1, ref.lockStartCol) + rowText(bounds->row1, ref.lockStartRow);
    case RefSlot::Kind::Range:
        return prefix + columnText(bounds->col1, ref.lockStartCol) + rowText(bounds->row1, ref.lockStartRow) + ":"
            + columnText(bounds->col2, ref.lockEndCol) + rowText(bounds->row2, ref.lockEndRow);
    case RefSlot::Kind::ColRange:
        return prefix + columnText(bounds->col1, false) + ":" + columnText(bounds->col2, false);
    case RefSlot::Kind::RowRange:
        return prefix + rowText(bounds->row1, false) + ":" + rowText(bounds->row2, false);
    case RefSlot::Kind::TitleCell:
        return "@[" + ref.title + "]";
    case RefSlot::Kind::TitleRange:
        return prefix + "[" + ref.title + "]";
    }
    return "#REF!";
}

} // namespace

std::vector<PillSpan> FormulaCompiler::pillSpans(const core::DocumentModel& document, const FormulaIr& ir,
    const Location& where, std::string* renderedText)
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
        const std::string label = renderReference(document, ir.refs[static_cast<std::size_t>(slot)], where);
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
    return referenceText(document, where, gridId, rect, ReferenceLocks{}, explicitTable);
}

std::string FormulaCompiler::referenceText(const core::DocumentModel& document, const Location& where,
    core::EntityId gridId, const CellRect& rect, const ReferenceLocks& locks, bool explicitTable)
{
    const core::Grid* grid = document.gridById(gridId);
    if (grid == nullptr || rect.row1 < 0 || rect.col1 < 0 || rect.row2 < rect.row1 || rect.col2 < rect.col1
        || rect.row2 >= grid->rowCount() || rect.col2 >= grid->colCount()) {
        return {};
    }
    RefSlot ref;
    ref.tableId = gridId;
    ref.explicitTable = explicitTable;
    ref.lockStartRow = locks.startRow;
    ref.lockStartCol = locks.startCol;
    ref.lockEndRow = locks.endRow;
    ref.lockEndCol = locks.endCol;
    if (rect.wholeColumns) {
        ref.kind = RefSlot::Kind::ColRange;
        ref.startColId = grid->colIdAt(rect.col1);
        ref.endColId = grid->colIdAt(rect.col2);
    } else if (rect.wholeRows) {
        ref.kind = RefSlot::Kind::RowRange;
        ref.startRowId = grid->rowIdAt(rect.row1);
        ref.endRowId = grid->rowIdAt(rect.row2);
    } else {
        ref.kind = rect.row1 == rect.row2 && rect.col1 == rect.col2 ? RefSlot::Kind::Cell : RefSlot::Kind::Range;
        ref.startRowId = grid->rowIdAt(rect.row1);
        ref.startColId = grid->colIdAt(rect.col1);
        ref.endRowId = grid->rowIdAt(rect.row2);
        ref.endColId = grid->colIdAt(rect.col2);
    }
    return renderReference(document, ref, where);
}

std::string FormulaCompiler::renderSource(const core::DocumentModel& document, const FormulaIr& ir, const Location& where)
{
    std::string text;
    pillSpans(document, ir, where, &text);
    return text;
}

FormulaIr FormulaCompiler::shifted(const core::DocumentModel& document, const FormulaIr& ir, const Location& from,
    const Location& to)
{
    FormulaIr out = ir;
    const int dRow = to.rowPos - from.rowPos;
    const int dCol = to.colPos - from.colPos;

    for (auto& ref : out.refs) {
        // References without a table prefix belong to the formula's table
        // and therefore move along when the formula is copied to another one.
        const bool follows = !ref.explicitTable;
        const core::Grid* source = document.gridById(follows ? from.tableId : ref.tableId);
        const core::Grid* target = document.gridById(follows ? to.tableId : ref.tableId);
        if (follows) {
            ref.tableId = to.tableId;
        }
        // Unlocked anchors follow the move; a position that leaves the target
        // table makes the reference dangling.
        const auto rowAfterClamped = [&](core::EntityId rowId, bool locked) {
            if (locked || source == nullptr || target == nullptr) {
                return locked ? rowId : core::kInvalidId;
            }
            const int pos = source->rowPos(rowId) + dRow;
            return pos >= 0 && pos < target->rowCount() ? target->rowIdAt(pos) : core::kInvalidId;
        };
        const auto colAfterClamped = [&](core::EntityId colId, bool locked) {
            if (locked || source == nullptr || target == nullptr) {
                return locked ? colId : core::kInvalidId;
            }
            const int pos = source->colPos(colId) + dCol;
            return pos >= 0 && pos < target->colCount() ? target->colIdAt(pos) : core::kInvalidId;
        };

        switch (ref.kind) {
        case RefSlot::Kind::Cell:
            ref.startRowId = rowAfterClamped(ref.startRowId, ref.lockStartRow);
            ref.startColId = colAfterClamped(ref.startColId, ref.lockStartCol);
            break;
        case RefSlot::Kind::Range:
            ref.startRowId = rowAfterClamped(ref.startRowId, ref.lockStartRow);
            ref.startColId = colAfterClamped(ref.startColId, ref.lockStartCol);
            ref.endRowId = rowAfterClamped(ref.endRowId, ref.lockEndRow);
            ref.endColId = colAfterClamped(ref.endColId, ref.lockEndCol);
            break;
        case RefSlot::Kind::ColRange:
            ref.startColId = colAfterClamped(ref.startColId, false);
            ref.endColId = colAfterClamped(ref.endColId, false);
            break;
        case RefSlot::Kind::RowRange:
            ref.startRowId = rowAfterClamped(ref.startRowId, false);
            ref.endRowId = rowAfterClamped(ref.endRowId, false);
            break;
        case RefSlot::Kind::TitleCell:
        case RefSlot::Kind::TitleRange:
            break; // titles do not move
        }
    }
    return out;
}

} // namespace ousia::formula
