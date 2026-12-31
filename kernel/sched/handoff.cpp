#include "handoff.hpp"
#include "admission.hpp"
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

Resume transfer(const Exchange &transaction, RouteClaims &claims, EventWait wait,
                arch::Frame &frame, Cpu &local) {
    auto &current = *local.current;
    const bool block = transaction.action == EventAction::block;
    if (block) {
        save_wait(current, frame);
        wait.block(current);
        current.assigned = false;
    }
    auto assignment = Assignment::additional;
    if (transaction.wake)
        assignment = resume_peer(*transaction.wake, local,
                                 block ? Assignment::replace_local : Assignment::additional);
    // No shared mailbox or blocked thread is touched below this point.
    claims.reset();
    if (!block) {
        frame.rax = result(status_of(transaction.action));
        return Resume::resume_current(local, frame, local.collect_wakes());
    }
    return after_block(local, assignment, Idle::poll);
}

Result<Resume> try_handoff(PendingBatch &batch, EventWait wait, arch::Frame &frame, Cpu &local) {
    if (!batch.transferable())
        return std::unexpected(Status::unsupported);
    return participate(
        local, Owners{*local.current->process},
        [&](auto &participant) -> Result<Resume> {
            local.admit();
            if (local.changes.pending())
                return std::unexpected(Status::unsupported);
            RouteClaims claims(participant);
            auto transaction = batch.try_route(claims, wait);
            if (!transaction)
                return std::unexpected(transaction.error());
            return transfer(*transaction, claims, wait, frame, local);
        },
        batch.owners());
}

} // namespace

Resume enter_ipc(arch::Frame &frame, Cpu &local) {
    auto &caller = *local.current;
    if (frame.rdi > u64(abi::EnterMode::call)) {
        frame.rax = result(Status::invalid);
        return Resume::ready(frame);
    }
    const EventWait wait{abi::EnterMode(frame.rdi), frame.rsi};
    if (!wait.exclusive() && immediate(frame, caller, wait))
        return Resume::ready(frame);
    // Freeze user input once. A failed preflight releases every claim
    // before handing the very same prefix to ordered delivery.
    PendingBatch batch(caller);
    if (auto switched = try_handoff(batch, wait, frame, local))
        return *switched;
    auto &process = *caller.process;
    SwitchLocks locks;
    frame.rax = result(batch.enter(wait, locks.tasks));
    return finish_call(local, frame, process, locks);
}
} // namespace kernel::sched
