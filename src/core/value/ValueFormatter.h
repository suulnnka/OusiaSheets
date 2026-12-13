#pragma once

#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"

#include <string>
#include <string_view>

namespace ousia::core {

// Environment a value is formatted for.
struct FormatContext {
    // Timezone used to render dates, minutes east of UTC.
    int utcOffsetMinutes = 0;
    // Currency applied when a currency format carries no code of its own.
    std::string defaultCurrency = "CNY";
};

// Turns cell values into display text (PRD section 5). Pure and
// locale-independent so that the canvas, CSV/PDF export and the headless CLI
// all print exactly the same text.
class ValueFormatter {
public:
    // Display text of *value* under *format*. Errors render as their label.
    static std::string text(const CellValue& value, const CellFormat& format, const FormatContext& context = FormatContext{});

    // Alignment implied by value and format; false means "align left".
    static bool alignRight(const CellValue& value, const CellFormat& format);
    static bool alignCenter(const CellValue& value, const CellFormat& format);

    // *symbol* is placed in front of the amount; negative styles follow the options.
    static std::string number(double value, const FormatOptions& options, std::string_view symbol = {});
    // Plain shortest number without grouping ("1200", "12.5", "1e21").
    static std::string plainNumber(double value);
    // Pattern tokens: yyyy yy MM dd HH mm ss SSS.
    static std::string dateTime(std::int64_t unixMs, std::string_view datePattern, std::string_view timePattern, int utcOffsetMinutes);
    // "1d 4h 30m 15s", omitting leading zero units.
    static std::string duration(double milliseconds);
};

} // namespace ousia::core
