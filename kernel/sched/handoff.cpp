#include "handoff.hpp"
#include "admission.hpp"
#include "clock.hpp"
#include "dispatch.hpp"
#include "ipc/route.hpp"
#include "task/syscall.hpp"

namespace kernel::sched {
namespace {
bool immediate(arch::Frame &frame, const Thread &caller, EventWait wait) {
    // Only this executing thread advances submitted and consumed.
    // A peer can publish directly to the CQ or set the inbox hint.
    // Changed indices always go through normal credit validation.
    const auto &q = caller.queue;
    if (__atomic_load_n(&q.sq->tail, __ATOMIC_ACQUIRE) != q.cq->submitted ||
        __atomic_load_n(&q.sq->consumed, __ATOMIC_ACQUIRE) != q.consumed ||
        caller.process->endpoint.pending())
        return false;
    const bool ready = __atomic_load_n(&q.cq->tail, __ATOMIC_ACQUIRE) != q.consumed;
    const auto action = wait.decide(ready);
    if (action == EventAction::block)
        return false;
    frame.rax = result(status_of(action));
    return true;
}

struct Handoff {
    EventAction action;
    Assignment assignment;
};

Handoff transfer(const Exchange &transaction, EventWait wait, arch::Frame &frame, Cpu &local) {
    auto &current = *local.current;
    const bool block = transaction.action == EventAction::block;
    if (block) {
        save_wait(current, frame);
        wait.block(current);
        current.assigned = false;
        local.current = nullptr;
    }
    auto assignment = Assignment::additional;
    if (transaction.wake)
        assignment = resume_peer(*transaction.wake, local,
                                 block ? Assignment::replace_local : Assignment::additional);
    return {transaction.action, assignment};
}

Result<Resume> try_handoff(PendingBatch &batch, arch::Frame &frame, Cpu &local) {
    auto outcome = participate(local, batch.owners, [&](auto &participant) -> Result<Handoff> {
        local.admit();
        if (local.changes.pending())
            return std::unexpected(Status::unsupported);
        auto transaction = batch.try_route(participant);
        if (!transaction)
            return std::unexpected(transaction.error());
        return transfer(*transaction, batch.wait, frame, local);
    });
    // The assignment pins the caller until it is saved. Only values can
    // outlive the endpoint claims once the wait is committed.
    if (!outcome)
        return std::unexpected(outcome.error());
    if (outcome->action == EventAction::block)
        return after_block(local, outcome->assignment, Idle::poll);
    frame.rax = result(status_of(outcome->action));
    return Resume::resume_current(local, frame);
}

} // namespace

Resume enter_ipc(arch::Frame &frame, Cpu &local) {
    auto &caller = *local.current;
    if (frame.rdi > u64(abi::EnterMode::call)) {
        frame.rax = result(Status::invalid);
        return Resume::ready(frame);
    }
    EventWait wait{abi::EnterMode(frame.rdi), frame.rsi};
    if (!wait.exclusive() && immediate(frame, caller, wait))
        return Resume::ready(frame);
    // Freeze user input once. A failed preflight releases every claim
    // before handing the very same prefix to ordered delivery.
    wait.deadline = wait_limit(wait.deadline, wait.mode == abi::EnterMode::wait_for);
    auto batch = PendingBatch::freeze(caller, wait);
    if (!batch) {
        frame.rax = result(batch.error());
        return Resume::ready(frame);
    }
    if (auto switched = try_handoff(*batch, frame, local))
        return *switched;
    auto &process = *caller.process;
    SwitchLocks locks;
    frame.rax = result(batch->enter(locks.tasks));
    return finish_call(local, frame, process, locks);
}
} // namespace kernel::sched
