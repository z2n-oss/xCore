#pragma once
#include "context.hpp"

namespace kernel::sched {
void tick(Cpu &local);
[[nodiscard]] bool expire_local(Cpu &local);
void expire(Cpu &local, TaskGuard &state);
[[nodiscard]] Result<Resume> try_sleep(arch::Frame &frame, Cpu &local);
} // namespace kernel::sched
