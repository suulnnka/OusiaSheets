#include "core/json/Json.h"

#include <charconv>
#include <cmath>
#include <limits>
#include <type_traits>
#include <utility>

namespace ousia::core {

namespace {

constexpr int kMaxDepth = 512;

struct ParseFailure {};

void appendUtf8(std::string& out, std::uint32_t codePoint)
{
    if (codePoint < 0x80) {
        out.push_back(static_cast<char>(codePoint));
    } else if (codePoint < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else if (codePoint < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
}

class Parser {
public:
    Parser(std::string_view text, std::string* error) : text_(text), error_(error) {}

    Json document()
    {
        if (text_.starts_with("\xEF\xBB\xBF")) {
            text_.remove_prefix(3);
        }
        skipWhitespace();
        Json value = parseValue(0);
        skipWhitespace();
        if (pos_ != text_.size()) {
            fail("trailing characters after JSON value");
        }
        return value;
    }

private:
    [[noreturn]] void fail(std::string_view what) const
    {
        if (error_ && error_->empty()) {
            *error_ = std::string(what) + " (offset " + std::to_string(pos_) + ")";
        }
        throw ParseFailure{};
    }

    char peek() const { return pos_ < text_.size() ? text_[pos_] : '\0'; }

    void skipWhitespace()
    {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
                break;
            }
            ++pos_;
        }
    }

    void expectLiteral(std::string_view literal)
    {
        if (!text_.substr(pos_).starts_with(literal)) {
            fail("invalid literal");
        }
        pos_ += literal.size();
    }

    Json parseValue(int depth)
    {
        if (depth > kMaxDepth) {
            fail("nesting too deep");
        }
        switch (peek()) {
        case '{': return parseObject(depth);
        case '[': return parseArray(depth);
        case '"': return Json(parseString());
        case 't': expectLiteral("true"); return Json(true);
        case 'f': expectLiteral("false"); return Json(false);
        case 'n': expectLiteral("null"); return Json(nullptr);
        case '-':
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9': return parseNumber();
        default: fail("unexpected character");
        }
    }

    Json parseObject(int depth)
    {
        ++pos_;
        Json::Object object;
        skipWhitespace();
        if (peek() == '}') {
            ++pos_;
            return Json(std::move(object));
        }
        while (true) {
            skipWhitespace();
            if (peek() != '"') {
                fail("expected object key");
            }
            std::string key = parseString();
            skipWhitespace();
            if (peek() != ':') {
                fail("expected ':' after object key");
            }
            ++pos_;
            skipWhitespace();
            object[key] = parseValue(depth + 1);
            skipWhitespace();
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == '}') {
                ++pos_;
                return Json(std::move(object));
            }
            fail("expected ',' or '}' in object");
        }
    }

    Json parseArray(int depth)
    {
        ++pos_;
        Json::Array array;
        skipWhitespace();
        if (peek() == ']') {
            ++pos_;
            return Json(std::move(array));
        }
        while (true) {
            skipWhitespace();
            array.push_back(parseValue(depth + 1));
            skipWhitespace();
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == ']') {
                ++pos_;
                return Json(std::move(array));
            }
            fail("expected ',' or ']' in array");
        }
    }

    std::uint32_t parseHex4()
    {
        if (pos_ + 4 > text_.size()) {
            fail("truncated \\u escape");
        }
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_ + static_cast<std::size_t>(i)];
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value |= static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                fail("invalid \\u escape");
            }
        }
        pos_ += 4;
        return value;
    }

    std::string parseString()
    {
        ++pos_; // opening quote
        std::string out;
        while (true) {
            if (pos_ >= text_.size()) {
                fail("unterminated string");
            }
            const char c = text_[pos_];
            if (c == '"') {
                ++pos_;
                return out;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                fail("control character in string");
            }
            if (c != '\\') {
                out.push_back(c);
                ++pos_;
                continue;
            }
            ++pos_;
            if (pos_ >= text_.size()) {
                fail("unterminated escape");
            }
            const char escape = text_[pos_++];
            switch (escape) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                std::uint32_t codePoint = parseHex4();
                if (codePoint >= 0xD800 && codePoint <= 0xDBFF && text_.substr(pos_).starts_with("\\u")) {
                    const std::size_t save = pos_;
                    pos_ += 2;
                    const std::uint32_t low = parseHex4();
                    if (low >= 0xDC00 && low <= 0xDFFF) {
                        codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (low - 0xDC00);
                    } else {
                        pos_ = save;
                        codePoint = 0xFFFD;
                    }
                } else if (codePoint >= 0xD800 && codePoint <= 0xDFFF) {
                    codePoint = 0xFFFD;
                }
                appendUtf8(out, codePoint);
                break;
            }
            default: fail("invalid escape sequence");
            }
        }
    }

    void consumeDigits()
    {
        const std::size_t start = pos_;
        while (peek() >= '0' && peek() <= '9') {
            ++pos_;
        }
        if (pos_ == start) {
            fail("expected digit");
        }
    }

    Json parseNumber()
    {
        const std::size_t start = pos_;
        if (peek() == '-') {
            ++pos_;
        }
        if (peek() == '0') {
            ++pos_; // "0" is the only integer with a leading zero
        } else {
            consumeDigits();
        }
        bool isReal = false;
        if (peek() == '.') {
            isReal = true;
            ++pos_;
            consumeDigits();
        }
        if (peek() == 'e' || peek() == 'E') {
            isReal = true;
            ++pos_;
            if (peek() == '+' || peek() == '-') {
                ++pos_;
            }
            consumeDigits();
        }
        const auto* first = text_.data() + start;
        const auto* last = text_.data() + pos_;
        if (!isReal) {
            std::int64_t integer = 0;
            if (std::from_chars(first, last, integer).ec == std::errc{}) {
                return Json(integer);
            }
        }
        double real = 0.0;
        if (std::from_chars(first, last, real).ec != std::errc{} || !std::isfinite(real)) {
            fail("number out of range");
        }
        return Json(real);
    }

    std::string_view text_;
    std::string* error_;
    std::size_t pos_ = 0;
};

void dumpString(const std::string& text, std::string& out)
{
    out.push_back('"');
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        switch (raw) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 0x20) {
                static const char* kHex = "0123456789abcdef";
                out += "\\u00";
                out.push_back(kHex[c >> 4]);
                out.push_back(kHex[c & 0x0F]);
            } else {
                out.push_back(raw);
            }
        }
    }
    out.push_back('"');
}

} // namespace

Json Json::fromStrings(const std::vector<std::string>& values)
{
    Array array;
    array.reserve(values.size());
    for (const auto& value : values) {
        array.emplace_back(value);
    }
    return Json(std::move(array));
}

std::vector<std::string> Json::toStrings(const Json& array)
{
    std::vector<std::string> out;
    if (array.isArray()) {
        out.reserve(array.size());
        for (const auto& item : array.array_) {
            out.push_back(item.isString() ? item.string_ : item.dump());
        }
    }
    return out;
}

bool Json::toBool(bool fallback) const
{
    switch (type_) {
    case Type::Boolean: return boolean_;
    case Type::Integer: return integer_ != 0;
    case Type::Real: return real_ != 0.0;
    default: return fallback;
    }
}

std::int64_t Json::toInt(std::int64_t fallback) const
{
    switch (type_) {
    case Type::Integer: return integer_;
    case Type::Real: return (real_ >= -9.2e18 && real_ <= 9.2e18) ? static_cast<std::int64_t>(real_) : fallback;
    case Type::Boolean: return boolean_ ? 1 : 0;
    default: return fallback;
    }
}

double Json::toDouble(double fallback) const
{
    switch (type_) {
    case Type::Integer: return static_cast<double>(integer_);
    case Type::Real: return real_;
    case Type::Boolean: return boolean_ ? 1.0 : 0.0;
    default: return fallback;
    }
}

std::string Json::toString(std::string fallback) const
{
    switch (type_) {
    case Type::String: return string_;
    case Type::Boolean:
    case Type::Integer:
    case Type::Real: return dump();
    default: return fallback;
    }
}

const Json& Json::nullValue()
{
    static const Json kNull;
    return kNull;
}

const Json& Json::operator[](std::string_view key) const
{
    if (type_ != Type::Object) {
        return nullValue();
    }
    const auto it = object_.find(key);
    return it == object_.end() ? nullValue() : it->second;
}

void Json::makeObject()
{
    if (type_ != Type::Object) {
        *this = Json(Object{});
    }
}

Json& Json::operator[](std::string_view key)
{
    makeObject();
    // std::map has no heterogeneous insert; do the lookup first to avoid
    // building a std::string for keys that already exist.
    const auto it = object_.find(key);
    if (it != object_.end()) {
        return it->second;
    }
    return object_.emplace(std::string(key), Json{}).first->second;
}

const Json* Json::find(std::string_view key) const
{
    if (type_ != Type::Object) {
        return nullptr;
    }
    const auto it = object_.find(key);
    return it == object_.end() ? nullptr : &it->second;
}

bool Json::contains(std::string_view key) const
{
    return find(key) != nullptr;
}

void Json::erase(std::string_view key)
{
    if (type_ == Type::Object) {
        object_.erase(std::string(key));
    }
}

const Json::Object& Json::items() const
{
    static const Object kEmpty;
    return type_ == Type::Object ? object_ : kEmpty;
}

void Json::makeArray()
{
    if (type_ != Type::Array) {
        *this = Json(Array{});
    }
}

Json& Json::push_back(Json value)
{
    makeArray();
    array_.push_back(std::move(value));
    return array_.back();
}

std::size_t Json::size() const
{
    switch (type_) {
    case Type::Array: return array_.size();
    case Type::Object: return object_.size();
    default: return 0;
    }
}

const Json& Json::operator[](std::size_t index) const
{
    if (type_ != Type::Array || index >= array_.size()) {
        return nullValue();
    }
    return array_[index];
}

Json& Json::operator[](std::size_t index)
{
    makeArray();
    if (index >= array_.size()) {
        array_.resize(index + 1);
    }
    return array_[index];
}

const Json::Array& Json::elements() const
{
    static const Array kEmpty;
    return type_ == Type::Array ? array_ : kEmpty;
}

std::optional<Json> Json::parse(std::string_view text, std::string* error)
{
    try {
        return Parser(text, error).document();
    } catch (const ParseFailure&) {
        if (error && error->empty()) {
            *error = "malformed JSON";
        }
        return std::nullopt;
    }
}

void Json::dumpTo(std::string& out) const
{
    switch (type_) {
    case Type::Null: out += "null"; break;
    case Type::Boolean: out += boolean_ ? "true" : "false"; break;
    case Type::Integer: {
        char buffer[24];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), integer_);
        out.append(buffer, result.ptr);
        break;
    }
    case Type::Real: {
        if (!std::isfinite(real_)) {
            out += "null"; // JSON cannot represent NaN or infinity
            break;
        }
        char buffer[40];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), real_);
        const std::string_view piece(buffer, static_cast<std::size_t>(result.ptr - buffer));
        out.append(piece);
        // Keep reals distinguishable from integers ("1.0", "1e30").
        if (piece.find_first_of(".eE") == std::string_view::npos) {
            out += ".0";
        }
        break;
    }
    case Type::String: dumpString(string_, out); break;
    case Type::Array: {
        out.push_back('[');
        bool first = true;
        for (const auto& item : array_) {
            if (!first) {
                out.push_back(',');
            }
            first = false;
            item.dumpTo(out);
        }
        out.push_back(']');
        break;
    }
    case Type::Object: {
        out.push_back('{');
        bool first = true;
        for (const auto& [key, item] : object_) {
            if (!first) {
                out.push_back(',');
            }
            first = false;
            dumpString(key, out);
            out.push_back(':');
            item.dumpTo(out);
        }
        out.push_back('}');
        break;
    }
    }
}

std::string Json::dump() const
{
    std::string out;
    dumpTo(out);
    return out;
}

bool operator==(const Json& a, const Json& b)
{
    if (a.type_ != b.type_) {
        return false;
    }
    switch (a.type_) {
    case Json::Type::Null: return true;
    case Json::Type::Boolean: return a.boolean_ == b.boolean_;
    case Json::Type::Integer: return a.integer_ == b.integer_;
    case Json::Type::Real: return a.real_ == b.real_;
    case Json::Type::String: return a.string_ == b.string_;
    case Json::Type::Array: return a.array_ == b.array_;
    case Json::Type::Object: return a.object_ == b.object_;
    }
    return false;
}

} // namespace ousia::core
