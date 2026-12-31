#pragma once
#include "task/lock.hpp"
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace kernel {
struct Process;
struct Thread;

namespace vm {
class RetiredRegions;
}

struct RouteClaims {
    TaskLock::Domain::Participant &scope;
    Claim server, client;

    explicit RouteClaims(TaskLock::Domain::Participant &admission) : scope(admission) {}

    void reset() {
        client.reset();
        server.reset();
    }
};

// Completion availability takes precedence over a partial submission.
// A wait timeout leaves previously accepted requests outstanding.
enum class EventAction : u8 { complete, block, busy, timeout };

struct EventWait {
    abi::EnterMode mode;
    u64 timeout;

    constexpr bool exclusive() const { return mode == abi::EnterMode::call; }

    void block(Thread &caller) const;

    constexpr EventAction decide(bool ready, bool partial = false) const {
        if (ready)
            return EventAction::complete;
        if (partial)
            return EventAction::busy;
        if (mode == abi::EnterMode::flush)
            return EventAction::complete;
        return timeout ? EventAction::block : EventAction::timeout;
    }
};

constexpr Status status_of(EventAction action) {
    if (action == EventAction::busy)
        return Status::busy;
    if (action == EventAction::timeout)
        return Status::timeout;
    return Status::ok;
}

struct Exchange {
    Thread *wake;
    EventAction action;
};

enum class BatchKind : u8 { ordered, requests, grants, replies };

// A frozen prefix of this CPU's submission scratch space. Validation is
// reused when an opportunistic handoff falls back to ordered admission.
class PendingBatch {
    Thread &caller_;
    const abi::Submission *items_;
    u64 head_;
    Owners owners_;
    u8 count_;
    BatchKind kind_{BatchKind::ordered};

    [[nodiscard]] bool accepts(EventWait wait) const;

  public:
    explicit PendingBatch(Thread &thread);

    bool transferable() const { return !count_ || kind_ != BatchKind::ordered; }

    [[nodiscard]] Owners owners() const { return owners_; }

    [[nodiscard]] Result<Exchange> try_route(RouteClaims &claims, EventWait wait);
    [[nodiscard]] Status enter(EventWait wait, TaskGuard &state);
};

void pump(Process &process, TaskGuard &state);
[[nodiscard]] Status cancel_request(Thread &caller, abi::Ticket ticket);
[[nodiscard]] Status respond(Process &server, u64 token, Status status, const abi::Message &message,
                             TaskGuard &state);
void disconnect(Process &process, vm::RetiredRegions &retired, TaskGuard &state);
void abandon(Thread &thread, vm::RetiredRegions &retired, TaskGuard &state);
} // namespace kernel
