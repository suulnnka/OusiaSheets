#include "core/layout/Autofill.h"

#include "core/util/Clock.h"
#include "core/util/Text.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ousia::core {

namespace {

struct NamedList {
    std::string_view items[12];
    std::size_t size;
};

// Lists that cycle when filled. Longer names first so that "Sept" never
// masks "September" for prefix matching.
constexpr std::array<NamedList, 10> kNamedLists{{
    {{"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"}, 12},
    {{"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"}, 12},
    {{"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"}, 7},
    {{"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"}, 7},
    {{"周日", "周一", "周二", "周三", "周四", "周五", "周六"}, 7},
    {{"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"}, 7},
    {{"Q1", "Q2", "Q3", "Q4"}, 4},
    {{"第一季度", "第二季度", "第三季度", "第四季度"}, 4},
    {{"一季度", "二季度", "三季度", "四季度"}, 4},
    {{"甲", "乙", "丙", "丁", "戊", "己", "庚", "辛", "壬", "癸"}, 10},
}};

bool nearlyEqual(double a, double b)
{
    return std::fabs(a - b) <= 1e-9 * std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

// A number embedded in a text, e.g. "Item007", "第3章", "12 kg".
struct EmbeddedNumber {
    std::string prefix;
    std::string digits; // as typed, keeps zero padding
    int width = 0;      // digits incl. leading zeros
    std::string suffix;
    double value = 0.0;
};

std::optional<EmbeddedNumber> splitEmbeddedNumber(const std::string& text)
{
    // The last digit run is the counter: "v2-beta3" counts the 3.
    const std::size_t digitsEnd = text.find_last_of("0123456789");
    if (digitsEnd == std::string::npos) {
        return std::nullopt;
    }
    std::size_t digitsStart = digitsEnd;
    while (digitsStart > 0 && text[digitsStart - 1] >= '0' && text[digitsStart - 1] <= '9') {
        --digitsStart;
    }
    EmbeddedNumber part;
    part.prefix = text.substr(0, digitsStart);
    part.digits = text.substr(digitsStart, digitsEnd - digitsStart + 1);
    part.suffix = text.substr(digitsEnd + 1);
    part.width = static_cast<int>(part.digits.size());
    part.value = static_cast<double>(std::strtoll(part.digits.c_str(), nullptr, 10));
    return part;
}

std::string formatWithWidth(double value, int width)
{
    const auto rounded = static_cast<long long>(std::llround(value));
    std::string digits = std::to_string(rounded);
    const bool negative = !digits.empty() && digits.front() == '-';
    if (negative) {
        digits.erase(digits.begin());
    }
    while (static_cast<int>(digits.size()) < width) {
        digits.insert(digits.begin(), '0');
    }
    return negative ? "-" + digits : digits;
}

// Continues an arithmetic progression; nullopt when the differences do not agree.
std::optional<std::vector<CellValue>> continueNumbers(const std::vector<CellValue>& seed, std::size_t count, CellValueType type)
{
    if (seed.size() == 1) {
        std::vector<CellValue> out;
        for (std::size_t i = 0; i < count; ++i) {
            out.push_back(seed.front());
        }
        return out;
    }
    const double step = seed[1].number() - seed[0].number();
    for (std::size_t i = 2; i < seed.size(); ++i) {
        if (!nearlyEqual(seed[i].number() - seed[i - 1].number(), step)) {
            return std::nullopt;
        }
    }
    std::vector<CellValue> out;
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const double value = seed.back().number() + step * static_cast<double>(i + 1);
        // Clean up binary noise such as 0.30000000000000004 in "0.1 0.2 0.3".
        const double magnitude = std::fabs(step) + std::fabs(value);
        const double cleaned = std::round(value * 1e12) / 1e12;
        out.push_back(type == CellValueType::Duration ? CellValue::durationMs(value)
                                                       : CellValue::number(std::fabs(cleaned - value) < magnitude * 1e-12 ? cleaned : value));
    }
    return out;
}

// Continues dates: by whole months when the seeds share a day of month, else
// linearly in milliseconds.
std::optional<std::vector<CellValue>> continueDates(const std::vector<CellValue>& seed, std::size_t count)
{
    const int offset = localUtcOffsetMinutes(static_cast<std::int64_t>(seed.front().number()));
    std::vector<CivilTime> civil;
    for (const auto& value : seed) {
        civil.push_back(civilFromUnixMs(static_cast<std::int64_t>(value.number()), offset));
    }
    std::vector<CellValue> out;
    if (seed.size() >= 2) {
        const bool sameDay = std::all_of(civil.begin(), civil.end(), [&](const CivilTime& c) {
            return c.day == civil.front().day && c.hour == civil.front().hour && c.minute == civil.front().minute
                && c.second == civil.front().second;
        });
        const int monthSpan = (civil[1].year - civil[0].year) * 12 + (civil[1].month - civil[0].month);
        if (sameDay && monthSpan >= 1 && civil[1].day <= 28) {
            bool regular = true;
            for (std::size_t i = 2; i < civil.size(); ++i) {
                const int span = (civil[i].year - civil[i - 1].year) * 12 + civil[i].month - civil[i - 1].month;
                if (span != monthSpan) {
                    regular = false;
                    break;
                }
            }
            if (regular) {
                CivilTime cursor = civil.back();
                for (std::size_t i = 0; i < count; ++i) {
                    const int total = (cursor.year * 12 + (cursor.month - 1)) + monthSpan;
                    cursor.year = total / 12;
                    cursor.month = total % 12 + 1;
                    out.push_back(CellValue::dateTime(unixMsFromCivil(cursor, offset)));
                }
                return out;
            }
        }
    }
    const double step = seed.size() >= 2 ? seed[1].number() - seed[0].number() : 24.0 * 3600000.0;
    for (std::size_t i = 0; i < count; ++i) {
        out.push_back(CellValue::dateTimeMs(seed.back().number() + step * static_cast<double>(i + 1)));
    }
    return out;
}

std::optional<std::vector<CellValue>> continueNamedList(const CellValue& first, std::size_t count)
{
    const std::string& text = first.text();
    for (const auto& list : kNamedLists) {
        for (std::size_t i = 0; i < list.size; ++i) {
            if (list.items[i] != text) {
                continue;
            }
            // Lists are ordered longest-first, so a full month name never
            // continues as an abbreviation.
            std::vector<CellValue> out;
            for (std::size_t n = 1; n <= count; ++n) {
                out.push_back(CellValue::text(std::string(list.items[(i + n) % list.size])));
            }
            return out;
        }
    }
    return std::nullopt;
}

} // namespace

std::vector<CellValue> extrapolateValues(const std::vector<CellValue>& seed, std::size_t count)
{
    std::vector<CellValue> out;
    if (seed.empty() || count == 0) {
        return out;
    }
    out.reserve(count);
    const CellValueType type = seed.front().type();

    if ((type == CellValueType::Number || type == CellValueType::Duration) && std::all_of(seed.begin(), seed.end(), [&](const CellValue& v) { return v.type() == type; })) {
        if (auto values = continueNumbers(seed, count, type)) {
            return std::move(*values);
        }
    }
    if (type == CellValueType::DateTime && std::all_of(seed.begin(), seed.end(), [](const CellValue& v) { return v.type() == CellValueType::DateTime; })) {
        if (auto values = continueDates(seed, count)) {
            return std::move(*values);
        }
    }

    const bool allText = std::all_of(seed.begin(), seed.end(), [](const CellValue& v) { return v.type() == CellValueType::String; });
    if (allText) {
        if (auto values = continueNamedList(seed.back(), count)) {
            return std::move(*values);
        }
        // Every seed must be "text + number" with identical text parts and
        // an arithmetic counter.
        std::vector<EmbeddedNumber> parts;
        for (const auto& value : seed) {
            auto part = splitEmbeddedNumber(value.text());
            if (!part || (!parts.empty() && (parts.front().prefix != part->prefix || parts.front().suffix != part->suffix))) {
                parts.clear();
                break;
            }
            parts.push_back(std::move(*part));
        }
        bool arithmetic = !parts.empty();
        for (std::size_t i = 2; i < parts.size(); ++i) {
            arithmetic = arithmetic && nearlyEqual(parts[i].value - parts[i - 1].value, parts[1].value - parts[0].value);
        }
        if (arithmetic) {
            const EmbeddedNumber& last = parts.back();
            const double step = parts.size() >= 2 ? parts[1].value - parts[0].value : 1.0;
            for (std::size_t i = 0; i < count; ++i) {
                std::string text = last.prefix;
                text += formatWithWidth(last.value + step * static_cast<double>(i + 1), last.width);
                text += last.suffix;
                out.push_back(CellValue::text(std::move(text)));
            }
            return out;
        }
    }

    // Fallback: repeat the seed pattern.
    for (std::size_t i = 0; i < count; ++i) {
        out.push_back(seed[i % seed.size()]);
    }
    return out;
}

} // namespace ousia::core
