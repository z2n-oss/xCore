#pragma once
#include "context.hpp"
#include "clock.hpp"

namespace kernel::sched {
inline void arm_earlier(Cpu &local, u64 deadline) {
    if (deadline >= local.alarm || !clock_page->scale)
        return;
    local.alarm = deadline;
    arch::arm_timer(clock_page->origin, deadline);
}

void resume_timer(Cpu &local);
[[nodiscard]] Resume timer_interrupt(Cpu &local, arch::Frame &frame);
[[nodiscard]] bool expire_local(Cpu &local, u64 time);
void expire(Cpu &local, TaskGuard &state, u64 time);
[[nodiscard]] Result<Resume> try_sleep(arch::Frame &frame, Cpu &local);
} // namespace kernel::sched
