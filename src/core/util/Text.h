#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ousia::core {

// ASCII-oriented string helpers plus the few UTF-8 helpers the model needs.
// Locale-independent by design: the .ousia file must parse identically on
// every platform.

// Removes surrounding whitespace (ASCII blanks, a leading UTF-8 BOM and the
// ideographic space U+3000) without copying.
std::string_view trim(std::string_view text);
std::string trimCopy(std::string_view text);

std::vector<std::string_view> split(std::string_view text, char separator, bool keepEmpty = true);

// ASCII-only case folding; multi-byte UTF-8 sequences are untouched.
std::string toLowerAscii(std::string_view text);
std::string toUpperAscii(std::string_view text);
bool iequalsAscii(std::string_view a, std::string_view b);

std::string replaceAll(std::string text, std::string_view from, std::string_view to);

// --- UTF-8 -----------------------------------------------------------------------------
void appendUtf8(std::string& out, std::uint32_t codePoint);
// Decodes the code point starting at *bytePos and advances it past the sequence.
// Returns U+FFFD for malformed input (always consuming at least one byte).
std::uint32_t decodeUtf8(std::string_view text, std::size_t& bytePos);
std::size_t utf8Length(std::string_view text);
// Byte offset of the n-th code point (clamped to text.size()).
std::size_t utf8ByteOffset(std::string_view text, std::size_t codePointIndex);

// Number formatting helpers shared by the value formatter and JSON codec.
// Shortest representation that round-trips ("1", "12.5", "1e+21").
std::string shortestNumber(double value);
// Fixed number of decimals; falls back to scientific notation for huge magnitudes.
std::string fixedNumber(double value, int decimals);
// Inserts thousands separators into the integer digits of a plain decimal string.
std::string groupThousands(const std::string& integerDigits, char separator = ',');

// Strict numeric parse (no leading/trailing garbage, no underscores, no hex).
std::optional<double> parseNumber(std::string_view text);
// Lenient parse of user input: surrounding blanks, thousands separators, an
// optional sign, an optional currency prefix ("$1,234.5", "-USD 99", "¥99")
// and an optional trailing "%" are accepted. *hadPercent reports the suffix.
std::optional<double> parseNumberLenient(std::string_view text, bool* hadPercent = nullptr);

} // namespace ousia::core
