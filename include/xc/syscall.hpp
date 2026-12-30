#pragma once
#include <xc/abi.hpp>

namespace xc {
struct Rings {
    abi::Submissions *submissions;
    const abi::Completions *completions;
};

Rings current_rings();

namespace detail {
[[noreturn]] void run_thread(i32 (*entry)(void *), void *argument, Rings rings);
void teardown_thread();

inline i64 invoke(abi::Call operation, u64 a = 0, u64 b = 0, u64 c = 0) {
    u64 number = u64(operation);
    asm volatile("syscall" : "+a"(number) : "D"(a), "S"(b), "d"(c) : "rcx", "r11", "cc", "memory");
    return i64(number);
}

template <class T> u64 address(T *ptr) {
    return reinterpret_cast<u64>(ptr);
}
} // namespace detail

template <class T> struct [[nodiscard]] Result {
    T value;
    Status status;

    explicit operator bool() const { return status == Status::ok; }
};

inline Status as_status(i64 value) {
    return value < 0 ? Status(value) : Status::ok;
}

inline u64 clock_ms() {
    return detail::invoke(abi::Call::clock);
}

inline unsigned cpu() {
    return detail::invoke(abi::Call::core);
}

inline u32 thread_id() {
    return detail::invoke(abi::Call::self);
}

inline u64 thread_pointer() {
    return detail::invoke(abi::Call::get_thread_pointer);
}

inline Status set_thread_pointer(u64 address) {
    return as_status(detail::invoke(abi::Call::set_thread_pointer, address));
}

struct ChildExit {
    i32 code;
    i32 vector; // -1 on normal exit
};

inline Result<u32> fork_process() {
    const auto rc = detail::invoke(abi::Call::fork_process);
    return {rc < 0 ? 0u : u32(rc), as_status(rc)};
}

inline Result<ChildExit> wait_process(u32 pid) {
    const auto rc = detail::invoke(abi::Call::wait_process, pid);
    return {{i32(rc), i32(rc >> 32) - 1}, as_status(rc)};
}

inline void yield() {
    detail::invoke(abi::Call::yield);
}

inline void sleep_ms(u64 ms) {
    detail::invoke(abi::Call::sleep, ms);
}

inline abi::Statistics statistics() {
    abi::Statistics value{};
    detail::invoke(abi::Call::stats, detail::address(&value));
    return value;
}

[[noreturn]] inline void exit_process(i32 code) {
    detail::invoke(abi::Call::exit_process, code);
    __builtin_trap();
}

[[noreturn]] inline void exit_thread(i32 code) {
    detail::teardown_thread();
    detail::invoke(abi::Call::thread_exit, code);
    __builtin_trap();
}

const abi::Startup &environment();
} // namespace xc
