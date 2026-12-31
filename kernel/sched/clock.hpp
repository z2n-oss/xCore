#pragma once
#include <xc/abi.hpp>

namespace kernel::sched {
inline xc::abi::Clock *clock_page;

inline xc::u64 now() {
    return __atomic_load_n(&clock_page->uptime_ms, __ATOMIC_ACQUIRE);
}

// The largest timestamp means an unbounded wait and never enters the heap.
constexpr xc::u64 expires_at(xc::u64 start, xc::u64 delay) {
    return delay < xc::forever - start ? start + delay : xc::forever;
}
} // namespace kernel::sched
