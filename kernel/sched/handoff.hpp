#pragma once
#include "context.hpp"

namespace kernel::sched {
[[nodiscard]] Resume enter_ipc(arch::Frame &frame, Cpu &local);
} // namespace kernel::sched
