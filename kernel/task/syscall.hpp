#pragma once
#include <xc/abi.hpp>
#include <xc/result.hpp>
#include <type_traits>

namespace kernel {
using namespace xc;

namespace arch {
struct Frame;
}

class TaskGuard;
struct Thread;

constexpr i64 result(Status status) {
    return i32(status);
}

// Signed machine words carry errors only at the syscall boundary.
template <class T> constexpr i64 encode(const Result<T> &outcome) {
    if (!outcome)
        return result(outcome.error());
    if constexpr (std::is_same_v<T, Handle>)
        return outcome->value;
    else if constexpr (std::is_same_v<T, Subject>)
        return outcome->revision;
    else
        return i64(*outcome);
}

[[nodiscard]] Status select_affinity(Thread &caller, Thread &target, u64 word, u64 mask);
bool handle_control(Thread &thread, arch::Frame &frame, TaskGuard &state);
void handle_syscall(Thread &thread, arch::Frame &frame, TaskGuard &state);
} // namespace kernel
