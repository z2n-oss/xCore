#pragma once
#include "arch/x86_64/thread_bases.hpp"
#include "ipc/state.hpp"
#include "index/deadlines.hpp"
#include "index/word_domain.hpp"
#include "lock.hpp"
#include "affinity.hpp"
#include "wait.hpp"
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace kernel {
namespace vm {
struct Region;
}

struct alignas(64) Thread {
    // A peer needs only this first line to detach and post a waiter.
    WaitState phase;
    CpuId cpu;
    bool assigned; // Live registers, a FIFO entry or a pending CPU post.
    Process *process;
    Waiters *wait_queue;
    Process *waiting_for;
    index::Links<Thread> links; // A waiter, a pending CPU post or a ready entry.
    Affinity affinity;

    u64 id;
    CpuId saved_on;
    bool detached;
    u64 exit_value;
    vm::Region *word_region;
    u64 word_va;
    u64 queue_base;
    arch::ThreadBases bases;
    Thread *joiner;
    arch::Frame frame;
    arch::Fpu fpu;
    alignas(64) Queue queue;
    index::Links<Thread> member_links; // Owned by the process until final departure.
    index::Links<Thread> change_links; // Ordered stop and affinity requests.
    index::Deadline timer;
    WordIndex::Hook key_hook;
    u64 word_order;
    u64 reservation_base; // Optional storage, guarded stack and the two rings.

    void detach();
    void unblock(i64 value);
    void block(Phase reason, u64 deadline = forever, u8 lane = 0);
    bool install(u64 entry, u64 arg, abi::ThreadStorage storage);
    bool install_rings(u64 address);
    void discard(TaskGuard &state);
    void retire();
};

static_assert(offsetof(Thread, id) == 64);
static_assert(sizeof(Thread) <= page_size);

Thread *find_thread(Thread &self, u64 id);
[[nodiscard]] Result<u64> new_thread(Thread &caller, u64 entry, u64 argument, u64 mask, u64 word,
                                     abi::ThreadStorage storage, TaskGuard &state);
void end_thread(Thread &thread, u64 value, i32 process_status, TaskGuard &state);
} // namespace kernel
