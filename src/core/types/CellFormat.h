#pragma once

#include "core/json/Json.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ousia::core {

// Cell data formats (PRD section 5). Stored in cell_formats as format_kind
// plus an options_json document.
enum class FormatKind : std::int8_t {
    Auto,
    Number,
    Currency,
    Percent,
    DateTime,
    Duration,
    Text,
    Checkbox,
    StarRating,
    Slider,
    Stepper,
    Popup,
};

// Persistent spelling used by the schema CHECK constraint ("auto", "number", ...).
std::string_view formatKindName(FormatKind kind);
std::optional<FormatKind> parseFormatKind(std::string_view name);
// Display name shown in the inspector.
std::string_view formatKindLabel(FormatKind kind);

struct FormatOptions {
    int decimals = -1; // < 0: as many as needed
    bool thousandsSep = true;
    bool scientific = false;
    bool negativeInRed = false;
    bool negativeInParens = false;
    std::string currencyCode = "CNY";
    std::string datePattern = "yyyy-MM-dd";
    std::string timePattern; // empty: do not show the time
    double min = 0.0;
    double max = 100.0;
    double step = 1.0;
    std::vector<std::string> popupOptions;

    friend bool operator==(const FormatOptions&, const FormatOptions&) = default;
};

struct CellFormat {
    FormatKind kind = FormatKind::Auto;
    FormatOptions options;

    bool isAutomatic() const { return kind == FormatKind::Auto; }
    // Formats sharing a kind but differing in options are distinct.
    static CellFormat of(FormatKind kind, FormatOptions options = FormatOptions{});
    friend bool operator==(const CellFormat&, const CellFormat&) = default;
    friend bool operator!=(const CellFormat&, const CellFormat&) = default;

    // Defaults that make sense for the kind (e.g. two decimals for currency).
    static CellFormat defaultsFor(FormatKind kind);
};

// Canonical, sorted-key JSON with only non-default options written. Doubles
// as options_json and as the dedup key of the format pool.
Json formatOptionsToJson(const FormatOptions& options);
FormatOptions formatOptionsFromJson(const Json& json);

// Whole format (adds "kind"); the inverse accepts documents with or without it.
Json cellFormatToJson(const CellFormat& format);
CellFormat cellFormatFromJson(const Json& json);

std::string currencySymbol(std::string_view currencyCode);

} // namespace ousia::core
