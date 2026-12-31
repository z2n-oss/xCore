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
    Claim server, client;

    void reset() {
        client.reset();
        server.reset();
    }
};

struct Exchange {
    Thread *wake{};
    bool block{};
    Status status{Status::ok};
};

enum class BatchKind : u8 { ordered, requests, grants, replies };

// A frozen prefix of this CPU's submission scratch space. Validation is
// reused when an opportunistic handoff falls back to ordered admission.
class PendingBatch {
    Thread &caller_;
    const abi::Submission *items_;
    u32 head_, count_;
    BatchKind kind_{BatchKind::ordered};

  public:
    explicit PendingBatch(Thread &thread);

    bool transferable() const { return !count_ || kind_ != BatchKind::ordered; }

    [[nodiscard]] Result<Exchange> try_route(RouteClaims &claims, bool wait, u64 timeout);
    i64 enter(bool wait, u64 timeout, TaskGuard &state);
};

void pump(Process &process);
i64 respond(Process &server, u64 token, Status status, const abi::Message &message);
void disconnect(Process &process, vm::RetiredRegions &retired);
void abandon(Thread &thread, vm::RetiredRegions &retired);
} // namespace kernel
