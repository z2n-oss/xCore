#include <xc/calendar.hpp>
#include <xc/text.hpp>
#include <errno.h>
#include <time.h>

namespace {
using namespace xc;

constexpr usize classic_size = 26;
thread_local tm broken;
thread_local char classic[classic_size];

constexpr i64 year(const tm &t) {
    return i64(t.tm_year) + 1900;
}

// Fold oversized fields into the same day count as the RTC. Even at both
// extremes of the six signed int fields the timestamp fits signed 64 bits.
constexpr time_t timestamp(const tm &t) {
    const auto carry = calendar::floor_div(t.tm_mon, 12);
    const auto month = unsigned(t.tm_mon - carry * 12) + 1;
    const auto days = calendar::day(year(t) + carry, month, 1) + t.tm_mday - 1;
    return days * calendar::seconds_per_day + i64(t.tm_hour) * 3600 + i64(t.tm_min) * 60 + t.tm_sec;
}

constexpr i64 iso_weekday(const tm &t) {
    return t.tm_wday ? t.tm_wday : 7;
}

struct IsoWeek {
    i64 year, number;
};

constexpr IsoWeek iso_week(const tm &t) {
    // The Thursday determines which ISO year owns a week.
    auto y = year(t);
    auto thursday = i64(t.tm_yday) + 4 - iso_weekday(t);
    if (thursday < 0) {
        --y;
        thursday += 365 + calendar::leap(y);
    } else if (const auto days = 365 + calendar::leap(y); thursday >= days) {
        ++y;
        thursday -= days;
    }
    return {y, 1 + thursday / 7};
}

constexpr const char *weekdays[] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                    "Thursday", "Friday", "Saturday"};
constexpr const char *months[] = {"January",   "February", "March",    "April",
                                  "May",       "June",     "July",     "August",
                                  "September", "October",  "November", "December"};

struct CalendarText {
    TextWriter out;
    const tm &t;

    // Keep one conversion loop across directives. Include the padding in the same write.
    [[gnu::noinline]] void number(i64 n, usize width = 2, char pad = '0') {
        char digits[20];
        auto *end = digits + sizeof(digits);
        auto *first = detail::digits<10>(end, n < 0 ? -u64(n) : u64(n));
        if (n < 0)
            *--first = '-';
        while (first != digits && usize(end - first) < width)
            *--first = pad;
        out.append(first, end - first);
    }

    void weekday(bool abbreviated) {
        const auto *s = unsigned(t.tm_wday) < 7 ? weekdays[t.tm_wday] : "???";
        out.append(s, abbreviated ? 3 : length(s));
    }

    void month(bool abbreviated) {
        const auto *s = unsigned(t.tm_mon) < 12 ? months[t.tm_mon] : "???";
        out.append(s, abbreviated ? 3 : length(s));
    }

    int twelve_hour() const {
        const int h = t.tm_hour % 12;
        return h ? h : 12;
    }

    void clock(bool seconds, bool half = false) {
        number(half ? twelve_hour() : t.tm_hour);
        out.append(':');
        number(t.tm_min);
        if (seconds) {
            out.append(':');
            number(t.tm_sec);
        }
    }

    void classic_date() {
        weekday(true);
        out.append(' ');
        month(true);
        out.append(' ');
        number(t.tm_mday, 2, ' ');
        out.append(' ');
        clock(true);
        out.append(' ');
        number(year(t), 1);
    }

    static constexpr i64 short_year(i64 y) { return y - 100 * calendar::floor_div(y, 100); }

    bool field(char code) {
        switch (code) {
        case '%':
            out.append('%');
            break;
        case 'n':
            out.append('\n');
            break;
        case 't':
            out.append('\t');
            break;
        case 'a':
        case 'A':
            weekday(code == 'a');
            break;
        case 'h':
        case 'b':
        case 'B':
            month(code != 'B');
            break;
        case 'c':
            classic_date();
            break;
        case 'C':
            number(calendar::floor_div(year(t), 100), 1);
            break;
        case 'd':
        case 'e':
            number(t.tm_mday, 2, code == 'd' ? '0' : ' ');
            break;
        case 'D':
        case 'x':
            number(i64(t.tm_mon) + 1);
            out.append('/');
            number(t.tm_mday);
            out.append('/');
            number(short_year(year(t)));
            break;
        case 'F':
            number(year(t), 1);
            out.append('-');
            number(i64(t.tm_mon) + 1);
            out.append('-');
            number(t.tm_mday);
            break;
        case 'g':
            number(short_year(iso_week(t).year));
            break;
        case 'G':
            number(iso_week(t).year, 1);
            break;
        case 'H':
            number(t.tm_hour);
            break;
        case 'I':
            number(twelve_hour());
            break;
        case 'j':
            number(i64(t.tm_yday) + 1, 3);
            break;
        case 'm':
            number(i64(t.tm_mon) + 1);
            break;
        case 'M':
            number(t.tm_min);
            break;
        case 'p':
            out.append(t.tm_hour < 12 ? "AM" : "PM");
            break;
        case 'r':
            clock(true, true);
            out.append(t.tm_hour < 12 ? " AM" : " PM");
            break;
        case 'R':
        case 'T':
        case 'X':
            clock(code != 'R');
            break;
        case 's':
            number(timestamp(t), 1);
            break;
        case 'S':
            number(t.tm_sec);
            break;
        case 'u':
            number(iso_weekday(t), 1);
            break;
        case 'U':
            number((i64(t.tm_yday) + 7 - t.tm_wday) / 7);
            break;
        case 'V':
            number(iso_week(t).number);
            break;
        case 'w':
            number(t.tm_wday, 1);
            break;
        case 'W':
            number((i64(t.tm_yday) + 8 - iso_weekday(t)) / 7);
            break;
        case 'y':
            number(short_year(year(t)));
            break;
        case 'Y':
            number(year(t), 1);
            break;
        case 'z':
        case 'Z':
            if (t.tm_isdst >= 0)
                out.append(code == 'z' ? "+0000" : "UTC");
            break;
        default:
            return false;
        }
        return true;
    }
};
} // namespace

extern "C" {
tm *gmtime_r(const time_t *seconds, tm *out) noexcept {
    const auto date = calendar::split(*seconds);
    const auto relative = date.year - 1900;
    if (relative < INT32_MIN || relative > INT32_MAX) {
        errno = EOVERFLOW;
        return nullptr;
    }
    const auto days = calendar::floor_div(*seconds, calendar::seconds_per_day);
    // The Unix epoch was Thursday. Shift by one extra week for negative remainders.
    const auto weekday = (days % 7 + 4 + 7) % 7;
    *out = {int(date.second),
            int(date.minute),
            int(date.hour),
            int(date.day),
            int(date.month) - 1,
            int(relative),
            int(weekday),
            int(days - calendar::first_day(date.year)),
            0,
            0,
            "UTC"};
    return out;
}

tm *gmtime(const time_t *seconds) noexcept {
    return gmtime_r(seconds, &broken);
}

tm *localtime_r(const time_t *seconds, tm *out) noexcept {
    return gmtime_r(seconds, out);
}

tm *localtime(const time_t *seconds) noexcept {
    return gmtime(seconds);
}

time_t timegm(tm *value) noexcept {
    const auto seconds = timestamp(*value);
    return gmtime_r(&seconds, value) ? seconds : -1;
}

time_t mktime(tm *value) noexcept {
    return timegm(value);
}

size_t strftime(char *out, size_t size, const char *format, const tm *value) noexcept {
    CalendarText text{{out, size}, *value};
    while (*format && !text.out.truncated()) {
        if (*format != '%') {
            text.out.append(*format++);
            continue;
        }
        ++format;
        if (*format == 'E' || *format == 'O')
            ++format;
        if (!text.field(*format++)) {
            errno = EINVAL;
            return 0;
        }
    }
    return text.out.truncated() ? 0 : text.out.size();
}

char *asctime_r(const tm *value, char *out) noexcept {
    CalendarText text{{out, classic_size}, *value};
    text.classic_date();
    text.out.append('\n');
    if (text.out.truncated()) {
        errno = EOVERFLOW;
        return nullptr;
    }
    return out;
}

char *asctime(const tm *value) noexcept {
    return asctime_r(value, classic);
}

char *ctime_r(const time_t *seconds, char *out) noexcept {
    tm value;
    return localtime_r(seconds, &value) ? asctime_r(&value, out) : nullptr;
}

char *ctime(const time_t *seconds) noexcept {
    return ctime_r(seconds, classic);
}
}
