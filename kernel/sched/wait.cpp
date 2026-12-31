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
// or ordered coverage. Finish remote timer removal under that protection
// before publishing a wake or allowing a thread to rearm on another CPU.
void Thread::detach() {
    if (wait_queue) {
        wait_queue->erase(*this);
        wait_queue = nullptr;
    }
    const auto wait = phase.read();
    if (wait.reason == Phase::word)
        process->word_waits->erase(wait.bucket, *this);
    if (waiting_for) {
        waiting_for->waiter = nullptr;
        waiting_for = nullptr;
    }
    if (wait.armed) {
        Cpu::cancel_timer(wait.owner, timer);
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
    if (reason == Phase::word) {
        wait_queue = &word_bucket(bucket).waiters;
        process->word_waits->insert(bucket, *this);
    }
    if (wait_queue)
        wait_queue->push(*this);
    const auto deadline = timeout == forever ? forever : expires_at(now(), timeout);
    WaitState::Snapshot wait{.bucket = u16(bucket), .reason = reason};
    if (deadline != forever) {
        auto &local = Cpu::local();
        wait.armed = true;
        wait.owner = local.id();
        local.timers.arm(timer, id, deadline);
    }
    phase.publish(wait);
}

} // namespace kernel
