#pragma once

#include "core/json/Json.h"

#include <string>
#include <string_view>

namespace ousia::core {

enum class HAlign : std::int8_t { Auto, Left, Center, Right };
enum class VAlign : std::int8_t { Top, Middle, Bottom };

std::string_view hAlignName(HAlign align);
HAlign parseHAlign(std::string_view name, HAlign fallback = HAlign::Auto);
std::string_view vAlignName(VAlign align);
VAlign parseVAlign(std::string_view name, VAlign fallback = VAlign::Middle);

struct BorderLine {
    std::string color; // "#RRGGBB"; empty means "no line"
    double width = 1.0;

    bool isVisible() const { return !color.empty(); }
    friend bool operator==(const BorderLine&, const BorderLine&) = default;
};

// Visual cell attributes (cell_styles.style_json). Every field defaults to
// "inherit": empty strings, zero size and Auto alignment are filled in from the
// row/column style, the table theme and the document defaults, in that order.
struct CellStyle {
    std::string fontFamily; // empty: document default font
    double fontSize = 0.0;  // 0: document default size
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strike = false;
    std::string textColor;
    std::string bgColor;
    HAlign hAlign = HAlign::Auto;
    VAlign vAlign = VAlign::Middle;
    bool wrapText = false;
    BorderLine top;
    BorderLine right;
    BorderLine bottom;
    BorderLine left;

    bool isInheritAll() const { return *this == CellStyle{}; }
    friend bool operator==(const CellStyle&, const CellStyle&) = default;
};

// Canonical JSON (dedup key of the style pool); only inherited fields omitted.
Json cellStyleToJson(const CellStyle& style);
CellStyle cellStyleFromJson(const Json& json);

// Table appearance (tables.theme_json).
struct TableTheme {
    // The defaults are the "基本" style of tableStylePresets(): a light header
    // with dark text, as on the mockups.
    std::string titleColor = "#1D2433";
    std::string headerFill = "#F0F2F5";
    std::string headerText = "#1D2433";
    std::string bodyFill = "#FFFFFF";
    std::string alternatingFill = "#F7F8FA";
    std::string borderColor = "#D5DAE1";
    std::string gridlineColor = "#E6E9EF"; // empty: hide inner gridlines
    std::string selectionFill = "#DCEBFF";
    std::string selectionBorder = "#2F7CF6";
    bool showHorizontalGrid = true;
    bool showVerticalGrid = true;

    friend bool operator==(const TableTheme&, const TableTheme&) = default;
};

Json tableThemeToJson(const TableTheme& theme);
TableTheme tableThemeFromJson(const Json& json);

struct TableStylePreset {
    std::string name;
    TableTheme theme;
};

// Built-in table styles offered by the format inspector.
const std::vector<TableStylePreset>& tableStylePresets();

} // namespace ousia::core
