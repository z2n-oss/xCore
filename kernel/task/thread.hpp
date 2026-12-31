#pragma once
#include "arch/x86_64/thread_bases.hpp"
#include "ipc/state.hpp"
#include "index/deadlines.hpp"
#include "lock.hpp"
#include "wait.hpp"
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace kernel {
struct alignas(64) Thread {
    static_assert(arch::max_cpus <= 16);
    // A peer needs only this first line to detach and post a waiter.
    WaitState phase;
    u32 cpu;
    bool assigned; // Live registers, a FIFO entry or a pending CPU post.
    u16 affinity;
    Process *process;
    Waiters *wait_queue;
    Process *waiting_for;
    index::Links<Thread> links; // A waiter, a pending CPU post or a ready entry.
    u64 word_pa;

    u64 id;
    u32 saved_on;
    i32 exit_status;
    u64 word_va; // Needed for range cancellation, off the wake path.
    u64 stack_base;
    u64 queue_base;
    arch::ThreadBases bases;
    Thread *joiner;
    arch::Frame frame;
    arch::Fpu fpu;
    Queue queue;
    index::Links<Thread> member_links; // Owned by the process until final departure.
    index::Links<Thread> change_links; // Ordered stop and affinity requests.
    index::Deadline timer;
    index::Links<Thread> word_links; // Per-address-space cancellation chain.

    void detach();
    void unblock(i64 value);
    void block(Phase reason, u64 timeout = forever, unsigned bucket = 0);
    bool install(u64 entry, u64 arg);
    bool install_rings(u64 address);
    void discard(TaskGuard &state);
    void retire();
};

static_assert(offsetof(Thread, id) == 64);
static_assert(sizeof(Thread) <= page_size);

Thread *find_thread(Thread &self, u64 id);
[[nodiscard]] Result<u64> new_thread(Process &process, u64 entry, u64 argument, u64 affinity,
                                     TaskGuard &state);
void end_thread(Thread &thread, i32 status, TaskGuard &state);
} // namespace kernel
