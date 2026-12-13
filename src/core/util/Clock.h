#pragma once

#include <cstdint>
#include <string>

namespace ousia::core {

// Wall-clock helpers. Dates are carried as milliseconds since the Unix epoch
// (UTC); civil conversions take an explicit UTC offset so that the core stays
// free of global locale/timezone state.

std::int64_t nowUnixMs();

struct CivilTime {
    int year = 1970;
    int month = 1; // 1..12
    int day = 1;   // 1..31
    int hour = 0;
    int minute = 0;
    int second = 0;
    int millisecond = 0;

    // 0 = Sunday .. 6 = Saturday
    int weekday() const;
    friend bool operator==(const CivilTime&, const CivilTime&) = default;
};

bool isLeapYear(int year);
int daysInMonth(int year, int month);

// Days since 1970-01-01 for a civil date (proleptic Gregorian).
std::int64_t daysFromCivil(int year, int month, int day);
CivilTime civilFromDays(std::int64_t days);

CivilTime civilFromUnixMs(std::int64_t unixMs, int utcOffsetMinutes);
std::int64_t unixMsFromCivil(const CivilTime& civil, int utcOffsetMinutes);

// Offset of the machine's local timezone at the given instant, in minutes
// east of UTC.
int localUtcOffsetMinutes(std::int64_t unixMs);

// "YYYY-MM-DDTHH:MM:SS.sssZ", used for document_meta timestamps.
std::string formatIsoTimestamp(std::int64_t unixMs);

} // namespace ousia::core
