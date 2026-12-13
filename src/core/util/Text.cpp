#include "core/util/Text.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <utility>

namespace ousia::core {

namespace {

bool isAsciiSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

// Whitespace worth trimming around user input: ASCII blanks, a UTF-8 BOM and
// the ideographic space U+3000 that CJK input methods commonly emit.
std::string_view trimLeft(std::string_view text)
{
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3);
    }
    while (!text.empty()) {
        if (isAsciiSpace(text.front())) {
            text.remove_prefix(1);
        } else if (text.starts_with("\xE3\x80\x80")) {
            text.remove_prefix(3);
        } else {
            break;
        }
    }
    return text;
}

std::string_view trimRight(std::string_view text)
{
    while (!text.empty()) {
        if (isAsciiSpace(text.back())) {
            text.remove_suffix(1);
        } else if (text.ends_with("\xE3\x80\x80")) {
            text.remove_suffix(3);
        } else {
            break;
        }
    }
    return text;
}

bool startsWithSymbol(std::string_view text, std::string_view symbol)
{
    // A multi-byte currency symbol must stand on its own (not be a prefix of a
    // longer number), which is guaranteed because digits never start with
    // those lead bytes.
    return text.starts_with(symbol);
}

} // namespace

std::string_view trim(std::string_view text)
{
    return trimRight(trimLeft(text));
}

std::string trimCopy(std::string_view text)
{
    return std::string(trim(text));
}

std::vector<std::string_view> split(std::string_view text, char separator, bool keepEmpty)
{
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = text.find(separator, start);
        const auto length = end == std::string_view::npos ? std::string_view::npos : end - start;
        const std::string_view part = text.substr(start, length);
        if (keepEmpty || !part.empty()) {
            parts.push_back(part);
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return parts;
}

std::string toLowerAscii(std::string_view text)
{
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

std::string toUpperAscii(std::string_view text)
{
    std::string out(text);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

bool iequalsAscii(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

std::string replaceAll(std::string text, std::string_view from, std::string_view to)
{
    if (from.empty()) {
        return text;
    }
    std::string out;
    std::size_t start = 0;
    while (true) {
        const std::size_t hit = text.find(from, start);
        if (hit == std::string::npos) {
            out.append(text, start, std::string::npos);
            return out;
        }
        out.append(text, start, hit - start);
        out.append(to);
        start = hit + from.size();
    }
}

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

std::uint32_t decodeUtf8(std::string_view text, std::size_t& bytePos)
{
    constexpr std::uint32_t kReplacement = 0xFFFD;
    if (bytePos >= text.size()) {
        return kReplacement;
    }
    const auto lead = static_cast<unsigned char>(text[bytePos]);
    if (lead < 0x80) {
        ++bytePos;
        return lead;
    }
    int length = 0;
    std::uint32_t codePoint = 0;
    if ((lead & 0xE0) == 0xC0) {
        length = 2;
        codePoint = lead & 0x1F;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
        codePoint = lead & 0x0F;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4;
        codePoint = lead & 0x07;
    } else {
        ++bytePos;
        return kReplacement;
    }
    for (int i = 1; i < length; ++i) {
        const std::size_t index = bytePos + static_cast<std::size_t>(i);
        if (index >= text.size()) {
            ++bytePos;
            return kReplacement;
        }
        const auto byte = static_cast<unsigned char>(text[index]);
        if ((byte & 0xC0) != 0x80) {
            ++bytePos;
            return kReplacement;
        }
        codePoint = (codePoint << 6) | (byte & 0x3F);
    }
    bytePos += static_cast<std::size_t>(length);
    return codePoint;
}

std::size_t utf8Length(std::string_view text)
{
    std::size_t count = 0;
    for (const char c : text) {
        if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) {
            ++count;
        }
    }
    return count;
}

std::size_t utf8ByteOffset(std::string_view text, std::size_t codePointIndex)
{
    std::size_t bytePos = 0;
    for (std::size_t index = 0; bytePos < text.size() && index < codePointIndex; ++index) {
        decodeUtf8(text, bytePos);
    }
    return bytePos;
}

std::string shortestNumber(double value)
{
    char buffer[40];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return std::string(buffer, result.ptr);
}

std::string fixedNumber(double value, int decimals)
{
    // Beyond 1e16 a fixed notation loses all meaning (and the fractional part
    // is long gone); shortest round-trip notation is more honest there.
    if (!std::isfinite(value) || decimals < 0 || std::fabs(value) >= 1e16) {
        return shortestNumber(value);
    }
    char buffer[400];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
    return buffer;
}

std::string groupThousands(const std::string& integerDigits, char separator)
{
    if (integerDigits.empty()) {
        return integerDigits;
    }
    const std::size_t signLength = integerDigits.front() == '-' || integerDigits.front() == '+' ? 1U : 0U;
    const std::size_t digitCount = integerDigits.size() - signLength;
    std::string out;
    out.reserve(integerDigits.size() + digitCount / 3);
    out.assign(integerDigits, 0, signLength);
    for (std::size_t i = 0; i < digitCount; ++i) {
        if (i > 0 && (digitCount - i) % 3 == 0) {
            out.push_back(separator);
        }
        out.push_back(integerDigits[signLength + i]);
    }
    return out;
}

std::optional<double> parseNumber(std::string_view text)
{
    if (text.empty()) {
        return std::nullopt;
    }
    const auto* first = text.data();
    const auto* last = text.data() + text.size();
    double value = 0.0;
    const auto result = std::from_chars(first, last, value);
    if (result.ec != std::errc{} || result.ptr != last || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

std::optional<double> parseNumberLenient(std::string_view text, bool* hadPercent)
{
    if (hadPercent != nullptr) {
        *hadPercent = false;
    }
    std::string_view rest = trim(text);

    // Optional sign, remembered so it can be moved in front of the number.
    char sign = '\0';
    if (!rest.empty() && (rest.front() == '+' || rest.front() == '-')) {
        sign = rest.front();
        rest.remove_prefix(1);
        rest = trimLeft(rest);
    }

    // Optional currency prefix: a symbol or a three-letter ISO code.
    static constexpr std::string_view kSymbols[] = {
        "$", "\xE2\x82\xAC" /* EUR */, "\xC2\xA3" /* GBP */, "\xC2\xA5" /* JPY */,
        "\xEF\xBF\xA5" /* fullwidth yen */, "\xE2\x82\xA9" /* KRW */, "\xE2\x82\xB9" /* INR */,
        "\xE2\x82\xBD" /* RUB */};
    bool hadCurrency = false;
    for (const auto symbol : kSymbols) {
        if (startsWithSymbol(rest, symbol)) {
            rest.remove_prefix(symbol.size());
            hadCurrency = true;
            break;
        }
    }
    if (!hadCurrency && rest.size() >= 3) {
        const bool isCode = std::all_of(rest.begin(), rest.begin() + 3, [](char c) { return c >= 'A' && c <= 'Z'; })
            && isAsciiSpace(rest[3]);
        if (isCode) {
            rest.remove_prefix(3);
        }
    }
    rest = trimLeft(rest);

    // Optional percent suffix.
    if (rest.ends_with('%')) {
        if (hadPercent != nullptr) {
            *hadPercent = true;
        }
        rest.remove_suffix(1);
    }

    // Thousands separators are dropped wherever they appear ("1,234.5", "1 234").
    std::string cleaned;
    cleaned.reserve(rest.size() + 1);
    // Only '-' is re-attached: some standard libraries reject a leading '+'.
    if (sign == '-') {
        cleaned.push_back(sign);
    }
    for (const char c : rest) {
        if (c != ',' && c != ' ') {
            cleaned.push_back(c);
        }
    }
    return parseNumber(cleaned);
}

} // namespace ousia::core
