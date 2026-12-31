#pragma once
#include "bench/affinity.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/thread.hpp>

namespace benchmark {
namespace bases {
using namespace services;
constexpr usize samples = 1024;
constexpr usize loops = 4096;

// Both paths execute the same pair of calls. Keep every compiler TLS
// access outside the interval in which FS can name the probe word.
[[gnu::noinline]] inline bool exchange(u64 home, u64 target) {
    auto argument = target;
    u64 status, midpoint, restored;
    auto call = u64(abi::Call::set_thread_pointer);
    asm volatile(
        "syscall\n"
        "movq %%rax, %[status]\n"
        "movq %%fs:0, %[mid]\n"
        "movq %%rsi, %%rdi\n"
        "movq %[set], %%rax\n"
        "syscall\n"
        "movq %%fs:0, %[end]"
        : "+a"(call),
          "+D"(argument), [status] "=&r"(status), [mid] "=&r"(midpoint), [end] "=r"(restored)
        : "S"(home), [set] "i"(u64(abi::Call::set_thread_pointer))
        : "rcx", "r11", "cc", "memory");
    if (call || restored != home)
        __builtin_trap();
    return !status && midpoint == target;
}

struct Trial {
    Percentiles rank;
    u64 elapsed;

    bool measure(u64 home, u64 target) {
        u64 values[samples];
        for (unsigned i = 0; i < 64; ++i)
            if (!exchange(home, target))
                return false;
        for (auto &sample : values) {
            const auto begin = timestamp();
            const bool result = exchange(home, target);
            const auto end = timestamp();
            if (!result || end <= begin)
                return false;
            sample = end - begin;
        }
        const auto begin = timestamp();
        for (usize i = 0; i < loops; ++i)
            if (!exchange(home, target))
                return false;
        const auto end = timestamp();
        elapsed = end - begin;
        rank = percentiles(values, samples);
        return end > begin && !cpu();
    }
};

inline int run() {
    const benchmark::Affinity previous;
    if (!previous || set_affinity(1) != Status::ok)
        return 1;
    ScopeExit restore{[&] { (void)previous.apply(); }};
    const auto home = detail::address(__builtin_thread_pointer());
    u64 probe = detail::address(&probe);
    Trial same{}, changed{};
    if (!home || home == probe || !same.measure(home, home) || !changed.measure(home, probe) ||
        detail::invoke(abi::Call::get_thread_pointer) != i64(home)) {
        line("BASE FAIL");
        return 1;
    }
    Text<320> row;
    row.append("BASE PASS cpus=")
        .decimal(cpu_count())
        .append(" samples=")
        .decimal(samples)
        .append(" loops=")
        .decimal(loops)
        .append(" same_p50=")
        .decimal(same.rank.p50)
        .append(" same_p95=")
        .decimal(same.rank.p95)
        .append(" same_p99=")
        .decimal(same.rank.p99)
        .append(" changed_p50=")
        .decimal(changed.rank.p50)
        .append(" changed_p95=")
        .decimal(changed.rank.p95)
        .append(" changed_p99=")
        .decimal(changed.rank.p99)
        .append(" same_tsc=")
        .decimal(same.elapsed)
        .append(" elapsed_tsc=")
        .decimal(changed.elapsed)
        .append('\n');
    return row.truncated() || print(row.c_str()) != Status::ok;
}
} // namespace bases
} // namespace benchmark
