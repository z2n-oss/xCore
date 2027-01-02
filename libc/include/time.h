#pragma once
#include <sys/types.h>
#include <xc/cdefs.h>

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define TIME_UTC 1

// The public C struct tags have standard spellings.
// NOLINTNEXTLINE(readability-identifier-naming)
struct timespec {
    time_t tv_sec;
    long tv_nsec;
};

// NOLINTNEXTLINE(readability-identifier-naming)
struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year;
    int tm_wday, tm_yday, tm_isdst;
    long tm_gmtoff;
    const char *tm_zone;
};

__XC_BEGIN_DECLS
struct tm *gmtime(const time_t *seconds) __XC_NOEXCEPT;
struct tm *gmtime_r(const time_t *seconds, struct tm *out) __XC_NOEXCEPT;
struct tm *localtime(const time_t *seconds) __XC_NOEXCEPT;
struct tm *localtime_r(const time_t *seconds, struct tm *out) __XC_NOEXCEPT;
time_t mktime(struct tm *value) __XC_NOEXCEPT;
time_t timegm(struct tm *value) __XC_NOEXCEPT;
size_t strftime(char *out, size_t size, const char *format, const struct tm *value) __XC_NOEXCEPT;
char *asctime(const struct tm *value) __XC_NOEXCEPT;
char *asctime_r(const struct tm *value, char *out) __XC_NOEXCEPT;
char *ctime(const time_t *seconds) __XC_NOEXCEPT;
char *ctime_r(const time_t *seconds, char *out) __XC_NOEXCEPT;
time_t time(time_t *result) __XC_NOEXCEPT;
double difftime(time_t end, time_t start) __XC_NOEXCEPT;
int timespec_get(struct timespec *ts, int base) __XC_NOEXCEPT;
int timespec_getres(struct timespec *ts, int base) __XC_NOEXCEPT;
int clock_gettime(clockid_t id, struct timespec *ts) __XC_NOEXCEPT;
int clock_getres(clockid_t id, struct timespec *resolution) __XC_NOEXCEPT;
int clock_settime(clockid_t id, const struct timespec *ts) __XC_NOEXCEPT;
int nanosleep(const struct timespec *duration, struct timespec *remaining);
__XC_END_DECLS
