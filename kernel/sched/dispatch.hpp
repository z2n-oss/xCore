#pragma once
#include "context.hpp"

namespace kernel::sched {
// Acquire the VM before process control. On departure release the
// outgoing VM guard before another owner can retire its address space.
struct SwitchLocks {
    TaskGuard tasks;
    Guard memory;

    void enter_interrupt(Cpu &local);

    void enter_vm(Process &process, Cpu &local) {
        memory.acquire(process.vm_lock, [&] { cooperate(local); });
    }
};

// Pass the caller's pre-syscall owner. An exiting thread may already
// have cleared its process pointer when this decision runs.
[[nodiscard]] Resume finish_call(Cpu &local, arch::Frame &frame, Process &process,
                                 SwitchLocks &locks);

enum class SliceEnd : u8 { timer, deadline, yield };
[[nodiscard]] Resume end_slice(Cpu &local, arch::Frame &frame, SliceEnd cause, u64 time = 0);
[[nodiscard]] Result<Resume> try_affinity(Cpu &local, arch::Frame &frame);
[[nodiscard]] Result<Resume> try_posted(Cpu &local, arch::Frame &frame);
[[nodiscard]] Resume finish_interrupt(Cpu &local, arch::Frame &frame, SwitchLocks &locks);
[[nodiscard]] Resume await_post(Cpu &local, u64 live_id);

// A direct local transfer can reuse the caller's load count. If the
// recipient runs remotely the caller still owes a departure.
enum class Assignment : u8 { additional, replace_local };
enum class Idle : u8 { park, poll };

void ready_local(Thread &thread, Cpu &local);
Assignment resume_peer(Thread &peer, Cpu &local, Assignment requested);
[[nodiscard]] Resume after_block(Cpu &local, Assignment assignment, Idle idle, u64 live_id = 0);
} // namespace kernel::sched
