#pragma once
#include "context.hpp"

namespace kernel::sched {
// A direct local transfer can reuse the caller's load count. If the
// recipient runs remotely the caller still owes a departure.
enum class Assignment : u8 { additional, replace_local };
enum class Idle : u8 { park, poll };

void ready_local(Thread &thread, Cpu &local);
Assignment resume_peer(Thread &peer, Cpu &local, Assignment requested);
[[nodiscard]] Resume after_block(Cpu &local, Assignment assignment, Idle idle);
} // namespace kernel::sched
