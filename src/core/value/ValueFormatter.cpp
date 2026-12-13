#include "core/value/ValueFormatter.h"

#include "core/util/Clock.h"
#include "core/util/Text.h"
#include "core/types/ErrorCode.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace ousia::core {

namespace {

// Number with at most *significance* significant digits. Returns the shortest
// string that still carries the value; "0.1 + 0.2" prints as "0.3".
std::string significantDigits(double magnitude, int significance)
{
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.*g", significance, magnitude);
    return buffer;
}

// Splits "1234.5" into its integer digits and the remainder starting at '.'.
void splitIntegerPart(const std::string& number, std::string& integer, std::string& rest)
{
    const std::size_t dot = number.find('.');
    if (dot == std::string::npos) {
        integer = number;
        rest.clear();
        return;
    }
    integer = number.substr(0, dot);
    rest = number.substr(dot);
}

// Significance used when a format leaves the decimal count open.
constexpr int kAutoSignificance = 12;

} // namespace

std::string ValueFormatter::plainNumber(double value)
{
    return shortestNumber(value);
}

std::string ValueFormatter::number(double value, const FormatOptions& options, std::string_view symbol)
{
    const bool negative = value < 0 || (value == 0 && std::signbit(value));
    const double magnitude = std::fabs(value);

    std::string digits;
    if (options.scientific) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.*e", options.decimals < 0 ? 6 : options.decimals, magnitude);
        digits = buffer;
    } else if (options.decimals < 0) {
        // Automatic: integers print without a fraction, everything else with
        // as many digits as needed.
        if (magnitude < 1e15 && magnitude == std::floor(magnitude)) {
            digits = std::to_string(static_cast<long long>(magnitude));
        } else {
            digits = significantDigits(magnitude, kAutoSignificance);
            if (digits.find('e') == std::string::npos) {
                // Trailing zeros of the automatic precision are noise.
                if (digits.find('.') != std::string::npos) {
                    while (!digits.empty() && digits.back() == '0') {
                        digits.pop_back();
                    }
                    if (!digits.empty() && digits.back() == '.') {
                        digits.pop_back();
                    }
                }
            }
        }
    } else {
        char buffer[400];
        std::snprintf(buffer, sizeof(buffer), "%.*f", options.decimals, magnitude);
        digits = buffer;
    }

    if (options.thousandsSep && digits.find('e') == std::string::npos) {
        std::string integer;
        std::string rest;
        splitIntegerPart(digits, integer, rest);
        digits = groupThousands(integer) + rest;
    }

    std::string out;
    if (negative) {
        if (options.negativeInParens) {
            out = "(" + std::string(symbol) + digits + ")";
        } else {
            out = "-" + std::string(symbol) + digits;
        }
    } else {
        out = std::string(symbol) + digits;
    }
    return out;
}

std::string ValueFormatter::dateTime(std::int64_t unixMs, std::string_view datePattern, std::string_view timePattern, int utcOffsetMinutes)
{
    const CivilTime civil = civilFromUnixMs(unixMs, utcOffsetMinutes);
    char buffer[160];
    std::string out;
    auto emit = [&](std::string_view pattern, bool time) {
        std::string piece(pattern);
        const auto replace = [&](std::string_view from, std::string_view to) {
            piece = replaceAll(std::move(piece), from, to);
        };
        replace("yyyy", std::to_string(civil.year));
        replace("YYYY", std::to_string(civil.year));
        std::snprintf(buffer, sizeof(buffer), "%02d", civil.year % 100);
        replace("yy", buffer);
        std::snprintf(buffer, sizeof(buffer), "%02d", civil.month);
        replace("MM", buffer);
        std::snprintf(buffer, sizeof(buffer), "%d", civil.month);
        replace("M", buffer);
        std::snprintf(buffer, sizeof(buffer), "%02d", civil.day);
        replace("dd", buffer);
        std::snprintf(buffer, sizeof(buffer), "%d", civil.day);
        replace("d", buffer);
        if (time) {
            std::snprintf(buffer, sizeof(buffer), "%02d", civil.hour);
            replace("HH", buffer);
            std::snprintf(buffer, sizeof(buffer), "%02d", civil.minute);
            replace("mm", buffer);
            std::snprintf(buffer, sizeof(buffer), "%02d", civil.second);
            replace("ss", buffer);
            std::snprintf(buffer, sizeof(buffer), "%03d", civil.millisecond);
            replace("SSS", buffer);
        }
        out += piece;
    };
    if (!datePattern.empty()) {
        emit(datePattern, false);
    }
    if (!timePattern.empty()) {
        if (!out.empty()) {
            out += ' ';
        }
        emit(timePattern, true);
    }
    return out;
}

std::string ValueFormatter::duration(double milliseconds)
{
    const bool negative = milliseconds < 0;
    double remaining = std::fabs(milliseconds);
    const double days = std::floor(remaining / 86400000.0);
    remaining -= days * 86400000.0;
    const double hours = std::floor(remaining / 3600000.0);
    remaining -= hours * 3600000.0;
    const double minutes = std::floor(remaining / 60000.0);
    remaining -= minutes * 60000.0;
    const double seconds = std::floor(remaining / 1000.0);
    remaining -= seconds * 1000.0;

    std::string out;
    const auto part = [&](double amount, std::string_view unit, bool force = false) {
        if (amount == 0 && !force) {
            return;
        }
        if (!out.empty()) {
            out += ' ';
        }
        char buffer[40];
        std::snprintf(buffer, sizeof(buffer), "%lld%s", static_cast<long long>(amount), std::string(unit).c_str());
        out += buffer;
    };
    part(days, "d");
    part(hours, "h");
    part(minutes, "m");
    if (remaining != 0) {
        // Sub-second precision keeps the fraction on the seconds term.
        if (!out.empty()) {
            out += ' ';
        }
        char buffer[40];
        std::snprintf(buffer, sizeof(buffer), "%.3fs", seconds + remaining / 1000.0);
        out += buffer;
    } else {
        part(seconds, "s", out.empty());
    }
    if (out.empty()) {
        return "0s";
    }
    return negative ? "-" + out : out;
}

bool ValueFormatter::alignRight(const CellValue& value, const CellFormat& format)
{
    switch (format.kind) {
    case FormatKind::Checkbox:
    case FormatKind::StarRating: return false;
    default: break;
    }
    if (value.type() == CellValueType::Number || value.type() == CellValueType::DateTime || value.type() == CellValueType::Duration) {
        return true;
    }
    // Text, booleans and errors align left.
    return false;
}

bool ValueFormatter::alignCenter(const CellValue& value, const CellFormat& format)
{
    return value.type() == CellValueType::Boolean || format.kind == FormatKind::Checkbox
        || format.kind == FormatKind::StarRating || format.kind == FormatKind::Popup;
}

std::string ValueFormatter::text(const CellValue& value, const CellFormat& format, const FormatContext& context)
{
    switch (value.type()) {
    case CellValueType::Empty:
    case CellValueType::Computed: return {};
    case CellValueType::Error: return std::string(errorLabel(value.errorCode()));
    case CellValueType::String:
    case CellValueType::Json: return value.text();
    case CellValueType::Boolean: return value.boolean() ? "true" : "false";
    case CellValueType::Number:
    case CellValueType::DateTime:
    case CellValueType::Duration: break;
    }
    const double raw = value.number();

    switch (format.kind) {
    case FormatKind::Auto:
        if (value.type() == CellValueType::Duration) {
            return duration(raw);
        }
        if (value.type() == CellValueType::DateTime) {
            // Midnight dates omit the time.
            const CivilTime civil = civilFromUnixMs(static_cast<std::int64_t>(raw), context.utcOffsetMinutes);
            const bool hasTime = civil.hour != 0 || civil.minute != 0 || civil.second != 0 || civil.millisecond != 0;
            return dateTime(static_cast<std::int64_t>(raw), "yyyy-MM-dd", hasTime ? "HH:mm:ss" : "", context.utcOffsetMinutes);
        }
        {
            FormatOptions automatic;
            automatic.thousandsSep = false;
            return number(raw, automatic);
        }
    case FormatKind::Number: return number(raw, format.options);
    case FormatKind::Currency: {
        std::string code = format.options.currencyCode.empty() ? context.defaultCurrency : format.options.currencyCode;
        return number(raw, format.options, currencySymbol(code));
    }
    case FormatKind::Percent: {
        FormatOptions options = format.options;
        options.thousandsSep = false;
        return number(raw * 100.0, options) + "%";
    }
    case FormatKind::DateTime:
        return dateTime(static_cast<std::int64_t>(raw), format.options.datePattern, format.options.timePattern, context.utcOffsetMinutes);
    case FormatKind::Duration: return duration(raw);
    case FormatKind::Text:
    case FormatKind::Slider:
    case FormatKind::Stepper:
    case FormatKind::StarRating:
    case FormatKind::Popup: return value.toPlainString();
    case FormatKind::Checkbox: return raw != 0 ? "true" : "false";
    }
    return value.toPlainString();
}

} // namespace ousia::core
