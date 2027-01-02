#pragma once
#include <xc/base.hpp>

namespace xc::calendar {
inline constexpr i64 seconds_per_day = 86400;
inline constexpr u64 nanoseconds = 1'000'000'000;

constexpr bool leap(i64 year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

// Months and days are one-based. Dates are proleptic Gregorian in UTC.
constexpr unsigned length(i64 year, unsigned month) {
    constexpr unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return month && month <= 12 ? days[month - 1] + (month == 2 && leap(year)) : 0;
}

constexpr i64 floor_div(i64 value, i64 positive) {
    return value / positive - (value % positive < 0);
}

constexpr i64 first_day(i64 year) {
    const auto y = year - 1;
    return 365 * y + floor_div(y, 4) - floor_div(y, 100) + floor_div(y, 400) - 719162;
}

constexpr i64 day(i64 year, unsigned month, unsigned date) {
    i64 days = first_day(year);
    for (unsigned m = 1; m < month; ++m)
        days += length(year, m);
    return days + date - 1;
}

struct Date {
    i64 year;
    unsigned month, day, hour, minute, second;

    constexpr bool valid() const {
        return day && day <= length(year, month) && hour < 24 && minute < 60 && second < 60;
    }

    constexpr i64 seconds() const {
        return calendar::day(year, month, day) * seconds_per_day + hour * 3600 + minute * 60 +
               second;
    }
};

constexpr Date split(i64 seconds) {
    const auto days = floor_div(seconds, seconds_per_day);
    auto within = seconds % seconds_per_day;
    if (within < 0)
        within += seconds_per_day;
    // Each complete 400-year cycle has 146097 days. The estimate differs
    // by at most one year, even before the Unix epoch.
    auto year = 1970 + floor_div(days * 400, 146097);
    if (days < first_day(year))
        --year;
    else if (days >= first_day(year + 1))
        ++year;
    unsigned date = unsigned(days - first_day(year)) + 1;
    unsigned month = 1;
    while (date > length(year, month)) {
        date -= length(year, month);
        ++month;
    }
    return {year,
            month,
            date,
            unsigned(within / 3600),
            unsigned(within / 60 % 60),
            unsigned(within % 60)};
}
} // namespace xc::calendar
