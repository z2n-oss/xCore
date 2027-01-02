#include "client/civil_time.hpp"
#include "error.hpp"
#include <xc/calendar.hpp>
#include <time.h>

namespace {
using namespace xc;
using namespace xc::calendar;

constexpr timespec split_ns(u64 ns) {
    return {time_t(ns / nanoseconds), long(ns % nanoseconds)};
}

constexpr Result<u64> combine(const timespec &t) {
    if (t.tv_sec < 0 || t.tv_nsec < 0 || u64(t.tv_nsec) >= nanoseconds)
        return std::unexpected(Status::invalid);
    if (u64(t.tv_sec) > (INT64_MAX - u64(t.tv_nsec)) / nanoseconds)
        return std::unexpected(Status::too_large);
    return u64(t.tv_sec) * nanoseconds + t.tv_nsec;
}
} // namespace

extern "C" {
int clock_gettime(clockid_t id, timespec *ts) noexcept {
    if (id == CLOCK_MONOTONIC) {
        *ts = split_ns(clock_ns());
        return 0;
    }
    if (id != CLOCK_REALTIME)
        return libc::fail(EINVAL);
    const auto now = services::civil::now();
    if (!now)
        return libc::fail(now.error());
    *ts = split_ns(*now);
    return 0;
}

int clock_getres(clockid_t id, timespec *resolution) noexcept {
    if (id != CLOCK_MONOTONIC && id != CLOCK_REALTIME)
        return libc::fail(EINVAL);
    if (resolution) {
        const auto &clock = detail::clock_page();
        const auto tick = clock.scale ? ((clock.scale - 1) >> 32) + 1 : clock.uncertainty_ns;
        *resolution = split_ns(tick);
    }
    return 0;
}

int clock_settime(clockid_t id, const timespec *ts) noexcept {
    if (id != CLOCK_REALTIME)
        return libc::fail(EINVAL);
    const auto utc = combine(*ts);
    if (!utc)
        return libc::fail(utc.error());
    const auto result = services::civil::adjust(services::civil::Op::set, *utc);
    if (result == Status::denied)
        return libc::fail(EPERM);
    return result == Status::ok ? 0 : libc::fail(result);
}

int nanosleep(const timespec *duration, timespec *) {
    const auto interval = combine(*duration);
    if (!interval)
        return libc::fail(interval.error());
    const auto deadline = Deadline::after_ns(*interval);
    if (!deadline.finite())
        return libc::fail(EOVERFLOW);
    sleep_until(deadline);
    return 0;
}

int timespec_get(timespec *ts, int base) noexcept {
    return base == TIME_UTC && !clock_gettime(CLOCK_REALTIME, ts) ? base : 0;
}

int timespec_getres(timespec *ts, int base) noexcept {
    return base == TIME_UTC && !clock_getres(CLOCK_REALTIME, ts) ? base : 0;
}

time_t time(time_t *result) noexcept {
    timespec now;
    const auto seconds = clock_gettime(CLOCK_REALTIME, &now) ? time_t(-1) : now.tv_sec;
    if (result)
        *result = seconds;
    return seconds;
}

double difftime(time_t end, time_t start) noexcept {
    return end >= start ? double(u64(end) - u64(start)) : -double(u64(start) - u64(end));
}
}
