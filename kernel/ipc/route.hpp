#pragma once
#include "task/lock.hpp"
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace kernel {
struct Process;
struct Thread;
class Admission;

namespace vm {
class RetiredRegions;
}

void initialize_ipc(unsigned cpus);

// Completion availability takes precedence over a partial submission.
// A wait timeout leaves previously accepted requests outstanding.
enum class EventAction : u8 { complete, block, busy, timeout };

struct EventWait {
    abi::EnterMode mode;
    u64 deadline;

    constexpr bool exclusive() const { return mode == abi::EnterMode::call; }

    void block(Thread &caller) const;

    constexpr EventAction decide(bool ready, bool partial = false) const {
        if (ready)
            return EventAction::complete;
        if (partial)
            return EventAction::busy;
        if (mode == abi::EnterMode::flush)
            return EventAction::complete;
        return deadline ? EventAction::block : EventAction::timeout;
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

    [[nodiscard]] EventAction apply(const Owners &scope, u32 consumed = 0);
    [[nodiscard]] Result<Exchange> try_group(Participation &claims);

    PendingBatch(Thread &caller, const abi::Submission *items, u64 head, u32 count, BatchKind kind,
                 EventWait intent);

  public:
    const InitialOwners owners;
    const EventWait wait;

    [[nodiscard]] static Result<PendingBatch> freeze(Thread &caller, EventWait wait);

    [[nodiscard]] Result<Exchange> try_route(Participation &claims);
    [[nodiscard]] Status enter(TaskGuard &state);
};

void pump(Process &process, TaskGuard &state);
[[nodiscard]] Status cancel_request(Thread &caller, abi::Ticket ticket);
[[nodiscard]] Result<Subject> request_subject(Process &server, abi::ReplyToken token,
                                              TaskGuard &state);
[[nodiscard]] Result<Subject> reserve_subject(Process &server, Handle authority);
[[nodiscard]] Result<Subject> issue_subject(Process &server, Handle authority,
                                            abi::ReplyToken token, Subject expected, Subject next,
                                            TaskGuard &state);
// The caller owns the server, credit origin and draft until it changes the
// guard. Spend this borrowed permission at commit, after all fallible work.
[[nodiscard]] Result<Admission *> launch_consent(Process &server, Process &draft,
                                                 abi::ReplyToken token, TaskGuard &state);
[[nodiscard]] Result<u64> lease_key(Process &server, abi::ReplyToken token, Handle handle,
                                    u64 bind_key, TaskGuard &state);
[[nodiscard]] Status respond(Process &server, abi::ReplyToken token, Status status,
                             const abi::Message &message, TaskGuard &state);
void disconnect(Process &process, vm::RetiredRegions &retired, TaskGuard &state);
void abandon(Thread &thread, vm::RetiredRegions &retired, TaskGuard &state);
} // namespace kernel
