#pragma once
#include <xc/async/executor.hpp>
#include <cstdio>
#include <cstdlib>

namespace scripted {
using namespace xc;
inline thread_local abi::Clock clock_page{};

inline void advance(Deadline until) {
    if (!until.finite())
        std::abort();
    clock_page.uptime_ms = monotonic::ceil_ms(until.absolute_ns());
}

inline void check(bool value, const char *reason) {
    if (!value) {
        std::fprintf(stderr, "%s\n", reason);
        std::abort();
    }
}
} // namespace scripted

inline const xc::abi::Initial &xc::environment() {
    static thread_local abi::Initial initial{};
    initial.clock_address = detail::address(&scripted::clock_page);
    return initial;
}
