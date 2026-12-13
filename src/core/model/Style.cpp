#include "core/model/Style.h"

#include "core/util/Text.h"

namespace ousia::core {

std::string_view hAlignName(HAlign align)
{
    switch (align) {
    case HAlign::Left: return "left";
    case HAlign::Center: return "center";
    case HAlign::Right: return "right";
    case HAlign::Auto: break;
    }
    return "auto";
}

HAlign parseHAlign(std::string_view name, HAlign fallback)
{
    if (name == "left") return HAlign::Left;
    if (name == "center") return HAlign::Center;
    if (name == "right") return HAlign::Right;
    if (name == "auto") return HAlign::Auto;
    return fallback;
}

std::string_view vAlignName(VAlign align)
{
    switch (align) {
    case VAlign::Top: return "top";
    case VAlign::Bottom: return "bottom";
    case VAlign::Middle: break;
    }
    return "middle";
}

VAlign parseVAlign(std::string_view name, VAlign fallback)
{
    if (name == "top") return VAlign::Top;
    if (name == "middle") return VAlign::Middle;
    if (name == "bottom") return VAlign::Bottom;
    return fallback;
}

namespace {

void writeBorder(Json& borders, std::string_view side, const BorderLine& line)
{
    if (!line.isVisible()) {
        return;
    }
    Json entry = Json::object();
    entry["color"] = line.color;
    if (line.width != 1.0) {
        entry["width"] = line.width;
    }
    borders[side] = std::move(entry);
}

BorderLine readBorder(const Json& borders, std::string_view side)
{
    BorderLine line;
    const Json& entry = borders[side];
    line.color = entry["color"].toString();
    line.width = entry["width"].toDouble(1.0);
    return line;
}

} // namespace

Json cellStyleToJson(const CellStyle& style)
{
    Json json = Json::object();
    if (!style.fontFamily.empty()) {
        json["fontFamily"] = style.fontFamily;
    }
    if (style.fontSize != 0.0) {
        json["fontSize"] = style.fontSize;
    }
    if (style.bold) json["bold"] = true;
    if (style.italic) json["italic"] = true;
    if (style.underline) json["underline"] = true;
    if (style.strike) json["strike"] = true;
    if (!style.textColor.empty()) json["textColor"] = style.textColor;
    if (!style.bgColor.empty()) json["bgColor"] = style.bgColor;
    if (style.hAlign != HAlign::Auto) json["hAlign"] = std::string(hAlignName(style.hAlign));
    if (style.vAlign != VAlign::Middle) json["vAlign"] = std::string(vAlignName(style.vAlign));
    if (style.wrapText) json["wrapText"] = true;

    Json borders = Json::object();
    writeBorder(borders, "top", style.top);
    writeBorder(borders, "right", style.right);
    writeBorder(borders, "bottom", style.bottom);
    writeBorder(borders, "left", style.left);
    if (!borders.empty()) {
        json["borders"] = std::move(borders);
    }
    return json;
}

CellStyle cellStyleFromJson(const Json& json)
{
    CellStyle style;
    style.fontFamily = json["fontFamily"].toString();
    style.fontSize = json["fontSize"].toDouble(0.0);
    style.bold = json["bold"].toBool(false);
    style.italic = json["italic"].toBool(false);
    style.underline = json["underline"].toBool(false);
    style.strike = json["strike"].toBool(false);
    style.textColor = json["textColor"].toString();
    style.bgColor = json["bgColor"].toString();
    style.hAlign = parseHAlign(json["hAlign"].toString());
    style.vAlign = parseVAlign(json["vAlign"].toString());
    style.wrapText = json["wrapText"].toBool(false);
    const Json& borders = json["borders"];
    style.top = readBorder(borders, "top");
    style.right = readBorder(borders, "right");
    style.bottom = readBorder(borders, "bottom");
    style.left = readBorder(borders, "left");
    return style;
}

Json tableThemeToJson(const TableTheme& theme)
{
    Json json = Json::object();
    json["titleColor"] = theme.titleColor;
    json["headerFill"] = theme.headerFill;
    json["headerText"] = theme.headerText;
    json["bodyFill"] = theme.bodyFill;
    json["alternatingFill"] = theme.alternatingFill;
    json["borderColor"] = theme.borderColor;
    json["gridlineColor"] = theme.gridlineColor;
    json["selectionFill"] = theme.selectionFill;
    json["selectionBorder"] = theme.selectionBorder;
    json["showHorizontalGrid"] = theme.showHorizontalGrid;
    json["showVerticalGrid"] = theme.showVerticalGrid;
    return json;
}

TableTheme tableThemeFromJson(const Json& json)
{
    TableTheme theme;
    theme.titleColor = json["titleColor"].toString(theme.titleColor);
    theme.headerFill = json["headerFill"].toString(theme.headerFill);
    theme.headerText = json["headerText"].toString(theme.headerText);
    theme.bodyFill = json["bodyFill"].toString(theme.bodyFill);
    theme.alternatingFill = json["alternatingFill"].toString(theme.alternatingFill);
    theme.borderColor = json["borderColor"].toString(theme.borderColor);
    theme.gridlineColor = json["gridlineColor"].toString(theme.gridlineColor);
    theme.selectionFill = json["selectionFill"].toString(theme.selectionFill);
    theme.selectionBorder = json["selectionBorder"].toString(theme.selectionBorder);
    theme.showHorizontalGrid = json["showHorizontalGrid"].toBool(true);
    theme.showVerticalGrid = json["showVerticalGrid"].toBool(true);
    return theme;
}

const std::vector<TableStylePreset>& tableStylePresets()
{
    static const std::vector<TableStylePreset> kPresets = [] {
        std::vector<TableStylePreset> presets;
        auto add = [&presets](std::string name, std::string headerFill, std::string headerText,
                              std::string bandFill, std::string border) {
            TableTheme theme;
            theme.headerFill = std::move(headerFill);
            theme.headerText = std::move(headerText);
            theme.alternatingFill = std::move(bandFill);
            theme.borderColor = std::move(border);
            presets.push_back(TableStylePreset{std::move(name), std::move(theme)});
        };
        add("基本", "#F0F2F5", "#1D2433", "#F7F8FA", "#D5DAE1");
        add("深色标题", "#2F3E53", "#FFFFFF", "#F3F5F8", "#D5DAE1");
        add("蓝色", "#3B6FD4", "#FFFFFF", "#EDF3FD", "#CBD9F2");
        add("紫色", "#7B61C9", "#FFFFFF", "#F3EFFB", "#DCD3F2");
        add("橙色", "#D9822B", "#FFFFFF", "#FDF3E8", "#F2DCBE");
        add("绿色", "#2F8F5B", "#FFFFFF", "#EBF6F0", "#C6E5D3");
        return presets;
    }();
    return kPresets;
}

} // namespace ousia::core
