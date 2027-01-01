#pragma once
#include <xc/clock.hpp>

namespace kernel::sched {
inline xc::abi::Clock *clock_page;

inline xc::u64 now_ns() {
    return xc::monotonic::read(*clock_page);
}

inline xc::u64 now() {
    return now_ns() / xc::monotonic::ms;
}

// Take a single sample before acquiring the wait domain. A deadline
// that passes during admission will trigger the next local alarm.
inline xc::u64 wait_limit(xc::u64 time, bool relative = false) {
    if (!time || time == xc::forever)
        return time;
    const auto start = now_ns();
    return relative        ? xc::monotonic::after(start, time, clock_page->uncertainty_ns)
           : time <= start ? 0
                           : time;
}
} // namespace kernel::sched
