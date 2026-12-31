#include "clock.hpp"
#include "cpu.hpp"
#include "scheduler.hpp"
#include "words.hpp"

namespace kernel {
using namespace sched;

BucketGuard sched::lock_wait(WaitState::Snapshot wait) {
    // The only competing holders are nonblocking participants. Ordered
    // control may queue behind one, preventing later attempts from barging.
    if (wait.reason == Phase::word)
        return BucketGuard(word_bucket(wait.bucket).lock);
    return {};
}

// Word waits always hold the bucket. Event waits hold the endpoint claim
// or ordered coverage. Only the arming CPU may edit its deadline tree.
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
        wait_queue = &word_bucket(bucket).waiters;
        if (!process->word_waits.post(slot))
            panic("duplicate word wait");
    }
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
