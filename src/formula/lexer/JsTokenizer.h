#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ousia::formula {

enum class TokenType : std::uint8_t {
    Ident,
    Number,
    String,       // '…' or "…"
    Regex,        // /…/flags
    TemplateText, // static chunk between the backticks / ${ } of a template literal
    Punct,        // operators, brackets, "${"
};

struct Token {
    TokenType type = TokenType::Punct;
    std::string_view text;  // slice of the tokenised source
    std::size_t offset = 0; // byte offset in the source

    bool is(std::string_view punct) const { return type == TokenType::Punct && text == punct; }
};

// JavaScript-aware tokenizer (doc 04 section 2.3). It tells strings, template
// literals, regular expressions and comments apart from code, so that the
// transpiler only ever inspects identifiers that JavaScript would also treat
// as identifiers.
//
// A template literal is emitted as: TemplateText chunks, a "${" punctuator
// for every hole, and a plain "}" punctuator closing it.
class JsTokenizer {
public:
    // Appends the tokens of *source* to *tokens*. Returns false and fills
    // *error* ("<message> at <line>:<column>") on a lexical error.
    static bool tokenize(std::string_view source, std::vector<Token>& tokens, std::string* error);
};

} // namespace ousia::formula
