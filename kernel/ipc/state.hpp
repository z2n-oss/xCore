#pragma once
#include "arch/x86_64/platform.hpp"
#include "index/list.hpp"
#include "index/slots.hpp"
#include "vm/metadata.hpp"
#include <xc/abi.hpp>

namespace kernel {
struct Process;
struct Thread;

inline constexpr usize inbox_size = abi::depth * arch::max_cpus;

// Both links belong to the target. An origin credit remains active
// through the reply, but occupies the inbox only until delivery.
struct Request {
    Thread *origin;
    Process *target;
    abi::ReplyToken token;
    u64 cookie, position;
    abi::Event *delivery;
    index::Links<Request> links;
    index::Links<Request> queued;
};

static_assert(sizeof(abi::Event) * abi::depth <= page_size);

struct Mailbox {
    usize waiting{};
    index::List<Request, &Request::queued> queued;
    index::List<Request> active;

    void enqueue(Request &request, abi::Event &message);
    void remove(Request &request);
};

struct Queue {
    abi::Submissions *sq;
    abi::Completions *cq;
    u32 consumed;
    u32 reserved;
    Slots<abi::depth> available;
    // The thread ID includes its generation. Sequence needs to be
    // unique only within this thread's lifetime.
    u64 sequence;
    vm::MetadataFrame outbox;
    Request pending[abi::depth];

    [[nodiscard]] bool install(abi::Submissions *submissions, abi::Completions *completions);
    bool refresh();
    bool room(u32 count = 1) const;

    bool idle() const { return !reserved && consumed == cq->tail; }

    // The origin owns this free credit. Its page is kernel-only and
    // stays pinned through delivery or withdrawal of the request.
    abi::Event &message(unsigned slot) {
        auto *storage = vm::direct(outbox.get()) + slot * sizeof(abi::Event);
        return *::new (storage) abi::Event;
    }
};
} // namespace kernel
