#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

int main(void) {
    const time_t before = -1;
    struct tm value;
    errno = 0;
    if (gmtime_r(&before, &value) != &value || value.tm_year != 69 || value.tm_mon != 11 ||
        value.tm_mday != 31 || value.tm_yday != 364 || value.tm_wday != 3 || value.tm_isdst ||
        value.tm_gmtoff || memcmp(value.tm_zone, "UTC", 4) || timegm(&value) != before || errno)
        return 1;

    const char expected[] = "Wed Dec 31 23:59:59 1969\n";
    char line[sizeof expected];
    if (ctime_r(&before, line) != line || memcmp(line, expected, sizeof line) ||
        memcmp(asctime(localtime(&before)), expected, sizeof line) ||
        memcmp(ctime(&before), expected, sizeof line))
        return 2;

    value = (struct tm){.tm_sec = -1, .tm_mday = 1, .tm_mon = -10, .tm_year = 101, .tm_isdst = -1};
    if (mktime(&value) != 951868799 || value.tm_mday != 29 || value.tm_mon != 1 ||
        value.tm_year != 100 || value.tm_yday != 59 || value.tm_isdst)
        return 3;
    value = (struct tm){.tm_mday = 29, .tm_mon = 1, .tm_year = 200};
    if (timegm(&value) != 4107542400 || value.tm_mday != 1 || value.tm_mon != 2)
        return 4;

    const time_t rollover = 1451606400;
    if (localtime_r(&rollover, &value) != &value || value.tm_wday != 5 ||
        gmtime(&rollover)->tm_year != 116)
        return 5;
    const char iso[] = "2016-01-01 00:00:00 +0000 UTC 2015-W53-5 001";
    char result[sizeof iso + 1] = {};
    const char *format = "%F %T %z %Z %G-W%V-%u %j";
    if (strftime(result, sizeof iso, format, &value) != sizeof iso - 1 ||
        memcmp(result, iso, sizeof iso))
        return 6;
    result[sizeof iso - 1] = '!';
    if (strftime(result, sizeof iso - 1, format, &value) || result[sizeof iso - 1] != '!' ||
        strftime(result, 0, format, &value))
        return 7;

    const time_t far = INT64_MAX;
    if (gmtime_r(&far, &value) || errno != EOVERFLOW)
        return 8;
    value = (struct tm){.tm_mday = 1, .tm_mon = 12, .tm_year = INT32_MAX};
    errno = 0;
    if (timegm(&value) != -1 || errno != EOVERFLOW || value.tm_year != INT32_MAX)
        return 9;
    value = (struct tm){.tm_mday = 1, .tm_year = 8100};
    errno = 0;
    if (asctime_r(&value, line) || errno != EOVERFLOW)
        return 10;
    return 47;
}
