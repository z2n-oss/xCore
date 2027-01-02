#pragma once
#include <xc/result.hpp>
#include <xc/deadline.hpp>
#include <xc/tcb.hpp>

namespace xc {
namespace detail {
i64 create_thread(u64 entry, u64 argument, u64 mask, u64 placement);
[[noreturn]] void run_thread(i32 (*entry)(void *), void *argument, Rings rings, u64 storage);
void teardown_thread();

inline i64 invoke_registers(abi::Call operation, u64 a, u64 &b, u64 &c) {
    u64 number = u64(operation);
    asm volatile("syscall"
                 : "+a"(number), "+S"(b), "+d"(c)
                 : "D"(a)
                 : "rcx", "r11", "cc", "memory");
    return i64(number);
}

inline i64 invoke(abi::Call operation, u64 a = 0, u64 b = 0, u64 c = 0) {
    return invoke_registers(operation, a, b, c);
}

inline i64 invoke_registers(abi::Call operation, u64 a, u64 &b, u64 &c, u64 d) {
    u64 number = u64(operation);
    register u64 fourth asm("r10") = d;
    asm volatile("syscall"
                 : "+a"(number), "+S"(b), "+d"(c)
                 : "D"(a), "r"(fourth)
                 : "rcx", "r11", "cc", "memory");
    return i64(number);
}

inline i64 invoke(abi::Call operation, u64 a, u64 b, u64 c, u64 d) {
    return invoke_registers(operation, a, b, c, d);
}

inline i64 invoke(abi::Call operation, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
    u64 number = u64(operation);
    register u64 fourth asm("r10") = d;
    register u64 fifth asm("r8") = e;
    register u64 sixth asm("r9") = f;
    asm volatile("syscall"
                 : "+a"(number), "+S"(b), "+d"(c)
                 : "D"(a), "r"(fourth), "r"(fifth), "r"(sixth)
                 : "rcx", "r11", "cc", "memory");
    return i64(number);
}

template <class T> u64 address(T *ptr) {
    return reinterpret_cast<u64>(ptr);
}
} // namespace detail

inline Status as_status(i64 value) {
    return value < 0 ? Status(value) : Status::ok;
}

inline unsigned cpu_count() {
    return detail::clock_page().cpus;
}

inline unsigned cpu() {
    return __atomic_load_n(&current_rings().completions->thread.cpu, __ATOMIC_ACQUIRE);
}

inline u64 thread_id() {
    return current_rings().completions->thread.id;
}

inline Status set_thread_pointer(u64 address) {
    return as_status(detail::invoke(abi::Call::set_thread_pointer, address));
}

struct ChildExit {
    i32 code;
    i32 vector; // -1 on normal exit
};

// The runtime coordinates its own locks. Only the calling thread survives
// in the child, so applications must still coordinate their shared state.
[[nodiscard]] Result<u64> fork_process();

[[nodiscard]] inline Result<ChildExit> wait_process(u64 pid) {
    const auto rc = detail::invoke(abi::Call::wait_process, pid);
    return decode_value(rc).transform(
        [](u64 value) { return ChildExit{i32(value), i32(value >> 32) - 1}; });
}

[[nodiscard]] inline abi::TaskLimits task_limits() {
    u64 threads{}, children{};
    detail::invoke_registers(abi::Call::task_limits, 0, threads, children);
    return {u32(threads), u32(children)};
}

[[nodiscard]] inline Result<> restrict_tasks(abi::TaskLimits limits) {
    const auto rc = detail::invoke(abi::Call::task_limits, 1, limits.threads, limits.children);
    if (rc < 0)
        return std::unexpected(Status(rc));
    return {};
}

inline void yield() {
    detail::invoke(abi::Call::yield);
}

inline void sleep_until(Deadline deadline) {
    detail::invoke(abi::Call::sleep, deadline.absolute_ns());
}

inline void sleep_ns(u64 ns) {
    sleep_until(Deadline::after_ns(ns));
}

inline void sleep_ms(u64 ms) {
    sleep_until(Deadline::after(ms));
}

inline abi::Statistics statistics() {
    abi::Statistics value{};
    detail::invoke(abi::Call::stats, detail::address(&value));
    return value;
}

[[nodiscard]] inline Result<abi::CpuStatistics> cpu_statistics(u32 index) {
    abi::CpuStatistics sample{};
    const auto rc =
        detail::invoke_registers(abi::Call::cpu_stats, index, sample.switches, sample.timer_irqs);
    if (rc < 0)
        return std::unexpected(Status(rc));
    return sample;
}

[[noreturn]] inline void exit_process(i32 code) {
    detail::invoke(abi::Call::exit_process, code);
    __builtin_trap();
}

// A join result is an opaque machine word. The last worker can supply a
// separate termination code for its process.
[[noreturn]] inline void exit_thread(u64 value, i32 process_status) {
    detail::teardown_thread();
    detail::invoke(abi::Call::thread_exit, value, process_status);
    __builtin_trap();
}

[[noreturn]] inline void exit_thread(i32 code) {
    exit_thread(u32(code), code);
}

} // namespace xc
