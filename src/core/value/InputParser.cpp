#include "core/value/InputParser.h"

#include "core/util/Clock.h"
#include "core/util/Text.h"

#include <cmath>
#include <string>

namespace ousia::core {

namespace {

bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool isSpace(char c)
{
    return c == ' ' || c == '\t';
}

// Reads an unsigned decimal integer at *pos; advances past it.
std::optional<int> readInt(std::string_view text, std::size_t& pos, int maxLength)
{
    const std::size_t start = pos;
    int value = 0;
    while (pos < text.size() && isDigit(text[pos]) && pos - start < static_cast<std::size_t>(maxLength)) {
        value = value * 10 + (text[pos] - '0');
        ++pos;
    }
    if (pos == start) {
        return std::nullopt;
    }
    return value;
}

bool isBooleanText(std::string_view lower, bool& value)
{
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on" || lower == "是" || lower == "\xE2\x9C\x93") {
        value = true;
        return true;
    }
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off" || lower == "否") {
        value = false;
        return true;
    }
    return false;
}

} // namespace

std::optional<std::string> formulaSourceOf(std::string_view text)
{
    if (!text.starts_with('=')) {
        return std::nullopt;
    }
    const std::string_view source = trim(text.substr(1));
    if (source.empty()) {
        return std::nullopt;
    }
    return std::string(source);
}

std::optional<double> parseDateTimeInput(std::string_view text)
{
    std::string_view rest = trim(text);
    std::size_t pos = 0;
    const auto year = readInt(rest, pos, 4);
    if (!year || *year < 100 || pos != 4 || pos >= rest.size()) {
        return std::nullopt;
    }
    const char dateSeparator = rest[pos];
    if (dateSeparator != '-' && dateSeparator != '/' && dateSeparator != '.') {
        return std::nullopt;
    }
    ++pos;
    const auto month = readInt(rest, pos, 2);
    if (!month || pos >= rest.size() || rest[pos] != dateSeparator) {
        return std::nullopt;
    }
    ++pos;
    const auto day = readInt(rest, pos, 2);
    if (!month || !day || *month < 1 || *month > 12 || *day < 1 || *day > daysInMonth(*year, *month)) {
        return std::nullopt;
    }

    CivilTime civil;
    civil.year = *year;
    civil.month = *month;
    civil.day = *day;
    if (pos < rest.size()) {
        const char separator = rest[pos];
        if (separator != ' ' && separator != 'T' && separator != 't') {
            return std::nullopt;
        }
        ++pos;
        const auto hour = readInt(rest, pos, 2);
        if (!hour || pos >= rest.size() || rest[pos] != ':') {
            return std::nullopt;
        }
        ++pos;
        const auto minute = readInt(rest, pos, 2);
        if (!hour || !minute || *hour > 23 || *minute > 59) {
            return std::nullopt;
        }
        civil.hour = *hour;
        civil.minute = *minute;
        if (pos < rest.size() && rest[pos] == ':') {
            ++pos;
            const auto second = readInt(rest, pos, 2);
            if (!second || *second > 60) {
                return std::nullopt;
            }
            civil.second = *second;
        }
    }
    if (pos != rest.size()) {
        return std::nullopt;
    }
    const double approximate = static_cast<double>(unixMsFromCivil(civil, 0));
    return static_cast<double>(unixMsFromCivil(civil, localUtcOffsetMinutes(static_cast<std::int64_t>(approximate))));
}

std::optional<double> parseDurationInput(std::string_view text)
{
    std::string_view rest = trim(text);
    if (rest.empty()) {
        return std::nullopt;
    }
    double total = 0.0;
    bool any = false;

    // Clock form H:MM[:SS] (optionally with a fractional second part).
    {
        std::size_t pos = 0;
        if (const auto hours = readInt(rest, pos, 6); hours && pos < rest.size() && rest[pos] == ':') {
            ++pos;
            const auto minutes = readInt(rest, pos, 2);
            if (minutes && *minutes < 60) {
                double seconds = 0.0;
                if (pos < rest.size() && rest[pos] == ':') {
                    ++pos;
                    const auto whole = readInt(rest, pos, 2);
                    if (!whole) {
                        return std::nullopt;
                    }
                    seconds = static_cast<double>(*whole);
                    if (pos < rest.size() && rest[pos] == '.') {
                        ++pos;
                        std::size_t fractionStart = pos;
                        const auto fraction = readInt(rest, pos, 3);
                        if (fraction) {
                            seconds += static_cast<double>(*fraction) / std::pow(10.0, static_cast<double>(pos - fractionStart));
                        }
                    }
                }
                if (pos == rest.size()) {
                    return (static_cast<double>(*hours) * 60.0 + static_cast<double>(*minutes)) * 60000.0 + seconds * 1000.0;
                }
            }
        }
    }

    // Unit form: a sequence of "<number><unit>" terms.
    std::size_t pos = 0;
    while (pos < rest.size()) {
        while (pos < rest.size() && isSpace(rest[pos])) {
            ++pos;
        }
        const std::size_t numberStart = pos;
        const auto whole = readInt(rest, pos, 9);
        double value = 0.0;
        std::size_t digits = 0;
        if (whole) {
            value = static_cast<double>(*whole);
            digits = pos - numberStart;
        }
        if (pos < rest.size() && rest[pos] == '.') {
            ++pos;
            const std::size_t fractionStart = pos;
            const auto fraction = readInt(rest, pos, 3);
            if (!fraction) {
                return std::nullopt;
            }
            value += static_cast<double>(*fraction) / std::pow(10.0, static_cast<double>(pos - fractionStart));
            digits = 1;
        }
        if (digits == 0) {
            return std::nullopt;
        }
        double unitMs = 0.0;
        if (rest.substr(pos).starts_with("ms")) {
            unitMs = 1.0;
            pos += 2;
        } else if (pos < rest.size()) {
            const char c = rest[pos];
            const char lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            switch (lower) {
            case 'd': unitMs = 86400000.0; ++pos; break;
            case 'h': unitMs = 3600000.0; ++pos; break;
            case 'm': unitMs = 60000.0; ++pos; break;
            case 's': unitMs = 1000.0; ++pos; break;
            default:
                if (rest.substr(pos).starts_with("\xE5\xA4\xA9")) { // 天
                    unitMs = 86400000.0;
                    pos += 3;
                } else if (rest.substr(pos).starts_with("\xE5\xB0\x8F\xE6\x97\xB6")) { // 小时
                    unitMs = 3600000.0;
                    pos += 6;
                } else if (rest.substr(pos).starts_with("\xE6\x97\xB6")) { // 时
                    unitMs = 3600000.0;
                    pos += 3;
                } else if (rest.substr(pos).starts_with("\xE5\x88\x86\xE9\x92\x9F")) { // 分钟
                    unitMs = 60000.0;
                    pos += 6;
                } else if (rest.substr(pos).starts_with("\xE5\x88\x86")) { // 分
                    unitMs = 60000.0;
                    pos += 3;
                } else if (rest.substr(pos).starts_with("\xE7\xA7\x92")) { // 秒
                    unitMs = 1000.0;
                    pos += 3;
                } else {
                    return std::nullopt;
                }
                break;
            }
        } else {
            // A bare number is read as minutes, like spreadsheets do for "90".
            unitMs = 60000.0;
        }
        total += value * unitMs;
        any = true;
    }
    if (!any) {
        return std::nullopt;
    }
    return total;
}

ParsedInput parseCellInput(std::string_view text, const CellFormat& format)
{
    ParsedInput out;
    const std::string_view trimmed = trim(text);

    switch (format.kind) {
    case FormatKind::Text:
        out.value = CellValue::text(std::string(text));
        return out;
    case FormatKind::Checkbox: {
        bool flag = false;
        if (isBooleanText(toLowerAscii(trimmed), flag)) {
            out.value = CellValue::boolean(flag);
        } else {
            out.value = CellValue::text(std::string(text));
        }
        return out;
    }
    case FormatKind::DateTime:
        if (auto ms = parseDateTimeInput(trimmed)) {
            out.value = CellValue::dateTimeMs(*ms);
            out.dateTimeInput = true;
            return out;
        }
        break;
    case FormatKind::Duration:
        if (auto ms = parseDurationInput(trimmed)) {
            out.value = CellValue::durationMs(*ms);
            return out;
        }
        break;
    case FormatKind::Number:
    case FormatKind::Currency:
    case FormatKind::Percent:
    case FormatKind::Slider:
    case FormatKind::Stepper:
    case FormatKind::StarRating: {
        bool percent = false;
        if (auto number = parseNumberLenient(trimmed, &percent)) {
            // A percent cell always shows its value multiplied by 100.
            const bool scale = format.kind == FormatKind::Percent;
            out.percentInput = percent || scale;
            out.value = CellValue::number(scale || percent ? *number / 100.0 : *number);
            return out;
        }
        break;
    }
    case FormatKind::Auto:
    case FormatKind::Popup:
        break;
    }

    // Automatic detection: number, date/time, boolean, text.
    if (trimmed.empty()) {
        return out;
    }
    if (auto ms = parseDateTimeInput(trimmed)) {
        out.value = CellValue::dateTimeMs(*ms);
        out.dateTimeInput = true;
        return out;
    }
    bool percent = false;
    if (auto number = parseNumberLenient(trimmed, &percent)) {
        out.percentInput = percent;
        out.value = CellValue::number(percent ? *number / 100.0 : *number);
        return out;
    }
    bool flag = false;
    if (isBooleanText(toLowerAscii(trimmed), flag)) {
        out.value = CellValue::boolean(flag);
        return out;
    }
    out.value = CellValue::text(std::string(text));
    return out;
}

} // namespace ousia::core
