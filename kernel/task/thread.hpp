#pragma once
#include "arch/x86_64/thread_bases.hpp"
#include "ipc/state.hpp"
#include "limits.hpp"
#include "lock.hpp"
#include "wait.hpp"
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace kernel {
struct Thread {
    WaitState phase;
    bool assigned; // Live registers, a FIFO entry or a pending CPU post.
    Process *process;
    u32 id;
    u32 saved_on;
    u64 stack_base;
    u64 queue_base;
    Process *waiting_for;
    Waiters *wait_queue;
    index::Links<Thread> links;
    u32 cpu;
    u64 affinity;
    u64 word_pa;
    u64 word_va;
    arch::ThreadBases bases;
    Thread *joiner;
    i32 exit_status;
    arch::Frame frame;
    arch::Fpu fpu;
    Queue queue;

    void detach();
    void unblock(i64 value);
    void block(Phase reason, u64 timeout = forever, unsigned bucket = 0);
    bool install(u64 entry, u64 arg);
    bool install_rings(u64 address);
    void discard(TaskGuard &state);
};

extern Thread threads[max_threads];
Thread *find_thread(Thread &self, u64 id);
[[nodiscard]] Result<u32> new_thread(Process &process, u64 entry, u64 argument, u64 affinity,
                                     TaskGuard &state);
void end_thread(Thread &thread, i32 status, TaskGuard &state);
} // namespace kernel
