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

void initialize_ipc(unsigned cpus);

struct RouteClaims {
    Admission::Participant &scope;
    Claim server, client;

    explicit RouteClaims(Admission::Participant &admission) : scope(admission) {}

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

enum class BatchKind : u8 { individual, requests, grants, replies };

// A frozen prefix of this CPU's submission scratch space. Validation is
// reused when an opportunistic handoff falls back to ordered admission.
class PendingBatch {
    Thread &caller_;
    const abi::Submission *items_;
    u64 head_;
    u32 count_;
    BatchKind kind_;

    [[nodiscard]] EventAction apply(u32 consumed = 0);
    [[nodiscard]] Result<Exchange> try_group(RouteClaims &claims);

    PendingBatch(Thread &caller, const abi::Submission *items, u64 head, u32 count, BatchKind kind,
                 EventWait intent);

  public:
    const InitialOwners owners;
    const EventWait wait;

    [[nodiscard]] static Result<PendingBatch> freeze(Thread &caller, EventWait wait);

    [[nodiscard]] Result<Exchange> try_route(RouteClaims &claims);
    [[nodiscard]] Status enter(TaskGuard &state);
};

void pump(Process &process, TaskGuard &state);
[[nodiscard]] Status cancel_request(Thread &caller, abi::Ticket ticket);
[[nodiscard]] Status respond(Process &server, abi::ReplyToken token, Status status,
                             const abi::Message &message, TaskGuard &state);
void disconnect(Process &process, vm::RetiredRegions &retired, TaskGuard &state);
void abandon(Thread &thread, vm::RetiredRegions &retired, TaskGuard &state);
} // namespace kernel
