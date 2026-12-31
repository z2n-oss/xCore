#include "clock.hpp"
#include "cpu.hpp"
#include "scheduler.hpp"
#include "words.hpp"

namespace kernel {
using namespace sched;
constinit WordBucket sched::words[Word::buckets];

// Hold ordered control or the claim for this wait. Remote owners can
// clear the phase tag but only the arming CPU may edit its deadline tree.
void Thread::detach() {
    const auto slot = this - threads;
    if (wait_queue) {
        wait_queue->erase(*this);
        wait_queue = nullptr;
    }
    const auto wait = phase.read();
    if (wait.reason == Phase::word)
        process->word_waits.erase(slot);
    if (waiting_for) {
        waiting_for->waiter = nullptr;
        waiting_for = nullptr;
    }
    if (wait.owner != arch::max_cpus) {
        auto &local = Cpu::local();
        if (wait.armed_on(local.id()))
            local.timers.erase(slot);
        phase = wait.reason;
    }
}

void Thread::unblock(i64 value) {
    detach();
    if (process->life == Life::running) {
        frame.rax = value;
        make_ready(*this);
    }
}

void Thread::block(Phase reason, u64 timeout, unsigned bucket) {
    const auto slot = this - threads;
    if (reason == Phase::word) {
        wait_queue = &words[bucket].waiters;
        if (!process->word_waits.post(slot))
            panic("duplicate word wait");
    }
    // With every credit already reserved, only a response can wake us.
    if (reason == Phase::event && queue.room())
        wait_queue = &process->endpoint.receivers;
    if (wait_queue)
        wait_queue->push(*this);
    const auto deadline = timeout == forever ? forever : expires_at(now(), timeout);
    unsigned owner = arch::max_cpus;
    if (deadline != forever) {
        auto &local = Cpu::local();
        owner = local.id();
        local.timers.set(slot, deadline);
    }
    phase.publish(reason, owner, bucket);
}

} // namespace kernel
