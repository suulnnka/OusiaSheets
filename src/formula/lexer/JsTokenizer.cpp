#include "formula/lexer/JsTokenizer.h"

#include <array>

namespace ousia::formula {

namespace {

bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool isIdentStart(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$'
        || static_cast<unsigned char>(c) >= 0x80;
}

bool isIdentPart(char c)
{
    return isIdentStart(c) || isDigit(c);
}

// After these words a "/" starts a regular expression rather than a division.
bool precedesRegex(std::string_view word)
{
    static constexpr std::string_view kWords[] = {
        "return", "typeof", "case", "in", "of", "instanceof", "new", "delete", "void",
        "throw", "yield", "await", "do", "else"};
    for (const auto candidate : kWords) {
        if (candidate == word) {
            return true;
        }
    }
    return false;
}

// Longest first, so that a plain loop implements maximal munch.
constexpr auto kPunctuators = std::to_array<std::string_view>({
    ">>>=", "...", "===", "!==", "**=", "<<=", ">>=", ">>>", "&&=", "||=", "?\?=",
    "=>", "==", "!=", "<=", ">=", "&&", "||", "??", "?.", "++", "--", "+=", "-=",
    "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "**", "::",
    "{", "}", "(", ")", "[", "]", ";", ",", "<", ">", "+", "-", "*", "/", "%",
    "&", "|", "^", "!", "~", "?", ":", "=", ".", "@", "#"});

class Tokenizer {
public:
    Tokenizer(std::string_view source, std::vector<Token>& tokens) : src_(source), out_(tokens) {}

    bool run()
    {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            const std::size_t start = pos_;
            if (isSpace(c)) {
                ++pos_;
                continue;
            }
            if (c == '/' && peek(1) == '/') {
                skipLineComment();
                continue;
            }
            if (c == '/' && peek(1) == '*') {
                if (!skipBlockComment(start)) {
                    return false;
                }
                continue;
            }
            if (c == '/') {
                if (regexAllowed_) {
                    if (!readRegex(start)) {
                        return false;
                    }
                } else if (!readPunctuator(start)) {
                    return false;
                }
                continue;
            }
            if (c == '\'' || c == '"') {
                if (!readString(start)) {
                    return false;
                }
                continue;
            }
            if (c == '`') {
                ++pos_;
                if (!readTemplateText()) {
                    return false;
                }
                continue;
            }
            if (isDigit(c) || (c == '.' && isDigit(peek(1)))) {
                readNumber();
                emit(TokenType::Number, start);
                continue;
            }
            if (isIdentStart(c)) {
                while (pos_ < src_.size() && isIdentPart(src_[pos_])) {
                    ++pos_;
                }
                emit(TokenType::Ident, start);
                continue;
            }
            if (c == '{') {
                braces_.push_back('{');
                ++pos_;
                emit(TokenType::Punct, start);
                continue;
            }
            if (c == '}') {
                if (!braces_.empty() && braces_.back() == '$') {
                    // Closes a template hole: the literal's text continues.
                    braces_.pop_back();
                    ++pos_;
                    emit(TokenType::Punct, start);
                    if (!readTemplateText()) {
                        return false;
                    }
                    continue;
                }
                if (!braces_.empty()) {
                    braces_.pop_back();
                }
                ++pos_;
                emit(TokenType::Punct, start);
                continue;
            }
            if (c == '(' || c == ')') {
                // "if (a) /re/" starts a regex; "(a + b) / 2" a division.
                const auto previous = out_.empty() ? std::string_view() : out_.back().text;
                const bool condition = c == '(' && (previous == "if" || previous == "while" || previous == "for" || previous == "with");
                if (c == '(') {
                    parens_.push_back(condition ? 'c' : 'o');
                } else if (!parens_.empty()) {
                    const bool closesCondition = parens_.back() == 'c';
                    parens_.pop_back();
                    ++pos_;
                    emit(TokenType::Punct, start);
                    regexAllowed_ = closesCondition;
                    continue;
                }
            }
            if (!readPunctuator(start)) {
                return fail("unexpected character", start);
            }
        }
        if (!braces_.empty() && braces_.back() == '$') {
            return fail("unterminated template literal", pos_);
        }
        return true;
    }

    const std::string& error() const { return error_; }

private:
    static bool isSpace(char c)
    {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    }

    char peek(std::size_t ahead = 0) const
    {
        return pos_ + ahead < src_.size() ? src_[pos_ + ahead] : '\0';
    }

    bool fail(std::string_view what, std::size_t at)
    {
        std::size_t line = 1;
        std::size_t lastLineStart = 0;
        for (std::size_t i = 0; i < at && i < src_.size(); ++i) {
            if (src_[i] == '\n') {
                ++line;
                lastLineStart = i + 1;
            }
        }
        error_ = std::string(what) + " at " + std::to_string(line) + ":" + std::to_string(at - lastLineStart + 1);
        return false;
    }

    void emit(TokenType type, std::size_t start)
    {
        out_.push_back(Token{type, src_.substr(start, pos_ - start), start});
        switch (type) {
        case TokenType::Ident: regexAllowed_ = precedesRegex(out_.back().text); break;
        case TokenType::Number:
        case TokenType::String:
        case TokenType::Regex:
        case TokenType::TemplateText: regexAllowed_ = false; break;
        case TokenType::Punct: {
            const std::string_view text = out_.back().text;
            // ")" would be ambiguous between "if (x) /re/" and "(a + b) / 2";
            // the division reading is by far the more common one.
            regexAllowed_ = text != ")" && text != "]" && text != "++" && text != "--";
            break;
        }
        }
    }

    void skipLineComment()
    {
        while (pos_ < src_.size() && src_[pos_] != '\n') {
            ++pos_;
        }
    }

    bool skipBlockComment(std::size_t start)
    {
        pos_ += 2;
        while (pos_ < src_.size() && !(src_[pos_] == '*' && peek(1) == '/')) {
            ++pos_;
        }
        if (pos_ >= src_.size()) {
            return fail("unterminated comment", start);
        }
        pos_ += 2;
        return true;
    }

    bool readString(std::size_t start)
    {
        const char quote = src_[pos_++];
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == quote) {
                ++pos_;
                emit(TokenType::String, start);
                return true;
            }
            if (c == '\\') {
                pos_ += 2;
                continue;
            }
            if (c == '\n' || c == '\r') {
                break;
            }
            ++pos_;
        }
        return fail("unterminated string", start);
    }

    // Reads the static text of a template literal from pos_ up to its closing
    // backtick or the next "${".
    bool readTemplateText()
    {
        const std::size_t start = pos_;
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == '\\') {
                pos_ += 2;
                continue;
            }
            if (c == '`') {
                ++pos_;
                if (pos_ - 1 > start) {
                    emit(TokenType::TemplateText, start);
                }
                return true;
            }
            if (c == '$' && peek(1) == '{') {
                if (pos_ > start) {
                    emit(TokenType::TemplateText, start);
                }
                pos_ += 2;
                braces_.push_back('$');
                emit(TokenType::Punct, pos_ - 2);
                return true;
            }
            ++pos_;
        }
        return fail("unterminated template literal", start);
    }

    bool readRegex(std::size_t start)
    {
        ++pos_;
        bool inClass = false;
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == '\\') {
                pos_ += 2;
                continue;
            }
            if (c == '[') {
                inClass = true;
            } else if (c == ']') {
                inClass = false;
            } else if (c == '/' && !inClass) {
                ++pos_;
                while (pos_ < src_.size() && isIdentPart(src_[pos_])) {
                    ++pos_;
                }
                emit(TokenType::Regex, start);
                return true;
            } else if (c == '\n' || c == '\r') {
                break;
            }
            ++pos_;
        }
        return fail("unterminated regular expression", start);
    }

    void readNumber()
    {
        if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X' || peek(1) == 'b' || peek(1) == 'B'
                || peek(1) == 'o' || peek(1) == 'O')) {
            pos_ += 2;
            while (pos_ < src_.size() && isIdentPart(src_[pos_])) {
                ++pos_;
            }
            return;
        }
        const auto consumeDigits = [this] {
            while (pos_ < src_.size() && (isDigit(src_[pos_]) || src_[pos_] == '_')) {
                ++pos_;
            }
        };
        consumeDigits();
        if (peek() == '.') {
            ++pos_;
            consumeDigits();
        }
        if (peek() == 'e' || peek() == 'E') {
            const std::size_t beforeExponent = pos_;
            ++pos_;
            if (peek() == '+' || peek() == '-') {
                ++pos_;
            }
            if (isDigit(peek())) {
                consumeDigits();
            } else {
                pos_ = beforeExponent; // "3e" as in "x = 3e" followed by an operator
            }
        }
        if (peek() == 'n') {
            ++pos_;
        }
    }

    bool readPunctuator(std::size_t start)
    {
        for (const auto candidate : kPunctuators) {
            if (src_.substr(pos_).starts_with(candidate)) {
                pos_ += candidate.size();
                emit(TokenType::Punct, start);
                return true;
            }
        }
        return fail("unexpected character", start);
    }

    std::string_view src_;
    std::vector<Token>& out_;
    std::size_t pos_ = 0;
    bool regexAllowed_ = true;
    std::string braces_; // '{' for blocks and object literals, '$' for template holes
    std::string parens_; // 'c' for if/while/for conditions, 'o' for every other group
    std::string error_;
};

} // namespace

bool JsTokenizer::tokenize(std::string_view source, std::vector<Token>& tokens, std::string* error)
{
    Tokenizer tokenizer(source, tokens);
    const bool ok = tokenizer.run();
    if (!ok && error != nullptr) {
        *error = tokenizer.error();
    }
    return ok;
}

} // namespace ousia::formula
