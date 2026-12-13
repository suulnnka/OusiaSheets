#include "core/types/CellFormat.h"

#include "core/util/Text.h"

#include <array>

namespace ousia::core {

namespace {

constexpr std::array<std::string_view, 12> kKindNames{
    "auto", "number", "currency", "percent", "date_time", "duration", "text",
    "checkbox", "star_rating", "slider", "stepper", "popup"};

constexpr std::array<std::string_view, 12> kKindLabels{
    "自动", "数字", "货币", "百分比", "日期与时间", "时长", "文本",
    "复选框", "星级评分", "滑块", "步进器", "弹出式菜单"};

constexpr std::array<std::pair<std::string_view, std::string_view>, 16> kCurrencySymbols{{
    {"CNY", "\xC2\xA5"}, {"JPY", "\xC2\xA5"}, {"USD", "$"}, {"EUR", "\xE2\x82\xAC"},
    {"GBP", "\xC2\xA3"}, {"KRW", "\xE2\x82\xA9"}, {"INR", "\xE2\x82\xB9"}, {"RUB", "\xE2\x82\xBD"},
    {"HKD", "HK$"}, {"AUD", "A$"}, {"CAD", "C$"}, {"NZD", "NZ$"}, {"SGD", "S$"}, {"TWD", "NT$"},
    {"CHF", "CHF "}, {"SEK", "kr "},
}};

std::size_t kindIndex(FormatKind kind)
{
    const auto index = static_cast<std::size_t>(kind);
    return index < kKindNames.size() ? index : 0;
}

} // namespace

std::string_view formatKindName(FormatKind kind)
{
    return kKindNames[kindIndex(kind)];
}

std::optional<FormatKind> parseFormatKind(std::string_view name)
{
    for (std::size_t i = 0; i < kKindNames.size(); ++i) {
        if (kKindNames[i] == name) {
            return static_cast<FormatKind>(i);
        }
    }
    return std::nullopt;
}

std::string_view formatKindLabel(FormatKind kind)
{
    return kKindLabels[kindIndex(kind)];
}

CellFormat CellFormat::of(FormatKind kind, FormatOptions options)
{
    CellFormat format;
    format.kind = kind;
    format.options = std::move(options);
    return format;
}

CellFormat CellFormat::defaultsFor(FormatKind kind)
{
    FormatOptions options;
    switch (kind) {
    case FormatKind::Currency: options.decimals = 2; break;
    case FormatKind::Number: options.decimals = -1; break;
    case FormatKind::Percent: options.decimals = 1; options.thousandsSep = false; break;
    case FormatKind::DateTime: options.decimals = -1; break;
    case FormatKind::StarRating: options.min = 0; options.max = 5; options.step = 1; break;
    case FormatKind::Slider:
    case FormatKind::Stepper: options.min = 0; options.max = 100; options.step = 1; break;
    default: break;
    }
    return CellFormat::of(kind, std::move(options));
}

Json formatOptionsToJson(const FormatOptions& options)
{
    const FormatOptions defaults;
    Json json = Json::object();
    if (options.decimals != defaults.decimals) {
        json["decimals"] = options.decimals;
    }
    if (options.thousandsSep != defaults.thousandsSep) {
        json["thousandsSep"] = options.thousandsSep;
    }
    if (options.scientific) {
        json["scientific"] = true;
    }
    if (options.negativeInRed) {
        json["negativeInRed"] = true;
    }
    if (options.negativeInParens) {
        json["negativeInParens"] = true;
    }
    if (options.currencyCode != defaults.currencyCode) {
        json["currencyCode"] = options.currencyCode;
    }
    if (options.datePattern != defaults.datePattern) {
        json["datePattern"] = options.datePattern;
    }
    if (!options.timePattern.empty()) {
        json["timePattern"] = options.timePattern;
    }
    if (options.min != defaults.min) {
        json["min"] = options.min;
    }
    if (options.max != defaults.max) {
        json["max"] = options.max;
    }
    if (options.step != defaults.step) {
        json["step"] = options.step;
    }
    if (!options.popupOptions.empty()) {
        json["popupOptions"] = Json::fromStrings(options.popupOptions);
    }
    return json;
}

FormatOptions formatOptionsFromJson(const Json& json)
{
    FormatOptions options;
    options.decimals = json["decimals"].toInt(options.decimals);
    options.thousandsSep = json["thousandsSep"].toBool(options.thousandsSep);
    options.scientific = json["scientific"].toBool(false);
    options.negativeInRed = json["negativeInRed"].toBool(false);
    options.negativeInParens = json["negativeInParens"].toBool(false);
    options.currencyCode = json["currencyCode"].toString(options.currencyCode);
    options.datePattern = json["datePattern"].toString(options.datePattern);
    options.timePattern = json["timePattern"].toString();
    options.min = json["min"].toDouble(options.min);
    options.max = json["max"].toDouble(options.max);
    options.step = json["step"].toDouble(options.step);
    options.popupOptions = Json::toStrings(json["popupOptions"]);
    if (options.step <= 0) {
        options.step = 1;
    }
    return options;
}

Json cellFormatToJson(const CellFormat& format)
{
    Json json = formatOptionsToJson(format.options);
    json["kind"] = std::string(formatKindName(format.kind));
    return json;
}

CellFormat cellFormatFromJson(const Json& json)
{
    CellFormat format;
    if (const auto kind = parseFormatKind(json["kind"].toString())) {
        format.kind = *kind;
    }
    format.options = formatOptionsFromJson(json);
    return format;
}

std::string currencySymbol(std::string_view currencyCode)
{
    if (currencyCode.empty()) {
        return {};
    }
    for (const auto& [code, symbol] : kCurrencySymbols) {
        if (iequalsAscii(code, currencyCode)) {
            return std::string(symbol);
        }
    }
    // Unknown ISO codes are shown as a prefix ("NOK 1 234,50").
    return toUpperAscii(currencyCode) + " ";
}

} // namespace ousia::core
