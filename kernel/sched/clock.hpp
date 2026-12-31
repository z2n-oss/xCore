#pragma once
#include <xc/abi.hpp>

namespace kernel::sched {
inline xc::abi::Clock *clock_page;

inline xc::u64 now() {
    return __atomic_load_n(&clock_page->uptime_ms, __ATOMIC_ACQUIRE);
}
} // namespace kernel::sched
