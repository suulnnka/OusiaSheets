#include "core/util/Clock.h"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace ousia::core {

std::int64_t nowUnixMs()
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

int CivilTime::weekday() const
{
    // 1970-01-01 was a Thursday (4).
    const std::int64_t days = daysFromCivil(year, month, day);
    return static_cast<int>(((days % 7) + 7 + 4) % 7);
}

bool isLeapYear(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

int daysInMonth(int year, int month)
{
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) {
        return 30;
    }
    if (month == 2 && isLeapYear(year)) {
        return 29;
    }
    return kDays[static_cast<std::size_t>(month - 1)];
}

// Howard Hinnant's civil calendar algorithms (public domain).
std::int64_t daysFromCivil(int year, int month, int day)
{
    const int y = year - (month <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const auto yearOfEra = static_cast<unsigned>(y - era * 400); // 0..399
    const auto monthIndex = static_cast<unsigned>(month);
    const unsigned dayOfYear = (153 * (monthIndex + (monthIndex > 2 ? -3 : 9)) + 2) / 5 + static_cast<unsigned>(day) - 1;
    const unsigned dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(dayOfEra) - 719468;
}

CivilTime civilFromDays(std::int64_t days)
{
    days += 719468;
    const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const auto dayOfEra = static_cast<unsigned>(days - era * 146097); // 0..146096
    const auto yearOfEra = static_cast<unsigned>((dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365);
    const std::int64_t year = static_cast<std::int64_t>(yearOfEra) + era * 400;
    const unsigned dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const unsigned mp = (5 * dayOfYear + 2) / 153;
    const unsigned day = dayOfYear - (153 * mp + 2) / 5 + 1;
    const unsigned month = mp + (mp < 10 ? 3 : static_cast<unsigned>(-9));
    CivilTime civil;
    civil.year = static_cast<int>(year + (month <= 2 ? 1 : 0));
    civil.month = static_cast<int>(month);
    civil.day = static_cast<int>(day);
    return civil;
}

CivilTime civilFromUnixMs(std::int64_t unixMs, int utcOffsetMinutes)
{
    std::int64_t shifted = unixMs + static_cast<std::int64_t>(utcOffsetMinutes) * 60000;
    std::int64_t days = shifted / 86400000;
    std::int64_t msOfDay = shifted % 86400000;
    if (msOfDay < 0) {
        msOfDay += 86400000;
        --days;
    }
    CivilTime civil = civilFromDays(days);
    civil.hour = static_cast<int>(msOfDay / 3600000);
    civil.minute = static_cast<int>(msOfDay / 60000 % 60);
    civil.second = static_cast<int>(msOfDay / 1000 % 60);
    civil.millisecond = static_cast<int>(msOfDay % 1000);
    return civil;
}

std::int64_t unixMsFromCivil(const CivilTime& civil, int utcOffsetMinutes)
{
    const std::int64_t days = daysFromCivil(civil.year, civil.month, civil.day);
    const std::int64_t msOfDay = static_cast<std::int64_t>(civil.hour) * 3600000
        + static_cast<std::int64_t>(civil.minute) * 60000
        + static_cast<std::int64_t>(civil.second) * 1000
        + civil.millisecond;
    return days * 86400000 + msOfDay - static_cast<std::int64_t>(utcOffsetMinutes) * 60000;
}

int localUtcOffsetMinutes(std::int64_t unixMs)
{
    const std::time_t seconds = static_cast<std::time_t>(unixMs / 1000);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &seconds) != 0) {
        return 0;
    }
    // The Windows C library has no tm_gmtoff, and MinGW's msvcrt lacks the
    // _get_timezone getters too: date the broken-down time as if it were UTC
    // and the difference is the offset.
    const std::time_t asUtc = _mkgmtime64(&local);
    if (asUtc == -1) {
        return 0;
    }
    return static_cast<int>((asUtc - seconds) / 60);
#else
    if (localtime_r(&seconds, &local) == nullptr) {
        return 0;
    }
    return static_cast<int>(local.tm_gmtoff / 60);
#endif
}

std::string formatIsoTimestamp(std::int64_t unixMs)
{
    const CivilTime civil = civilFromUnixMs(unixMs, 0);
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
        civil.year, civil.month, civil.day, civil.hour, civil.minute, civil.second, civil.millisecond);
    return buffer;
}

} // namespace ousia::core
