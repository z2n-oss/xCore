#pragma once
#include <sys/types.h>
#include <xc/cdefs.h>

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define TIME_UTC 1

struct timespec {
    time_t tv_sec;
    long tv_nsec;
};

__XC_BEGIN_DECLS
time_t time(time_t *result) __XC_NOEXCEPT;
double difftime(time_t end, time_t start) __XC_NOEXCEPT;
int timespec_get(struct timespec *ts, int base) __XC_NOEXCEPT;
int timespec_getres(struct timespec *ts, int base) __XC_NOEXCEPT;
int clock_gettime(clockid_t id, struct timespec *ts) __XC_NOEXCEPT;
int clock_getres(clockid_t id, struct timespec *resolution) __XC_NOEXCEPT;
int clock_settime(clockid_t id, const struct timespec *ts) __XC_NOEXCEPT;
int nanosleep(const struct timespec *duration, struct timespec *remaining);
__XC_END_DECLS
