#pragma once
#include "arch/x86_64/platform.hpp"
#include "task/subject.hpp"
#include "index/list.hpp"
#include "index/slots.hpp"
#include "vm/metadata.hpp"
#include <xc/abi.hpp>

namespace kernel {
struct Process;
struct Thread;

// The origin owns a credit through the terminal response. The target
// links that credit once, in submission order.
struct Request {
    Thread *origin;
    Process *target;
    u64 correlation; // Zero when inactive. The origin supplies the full TID.
    u64 cookie;
    Admission admission;
    abi::Event *delivery;
    index::Links<Request> links;
};

static_assert(sizeof(Request) == 64);
static_assert(sizeof(abi::Event) * abi::depth <= page_size);

struct Mailbox {
    u32 waiting{};
    u32 limit{abi::default_inbox};
    // An empty inbox is a prerequisite for a waiting receiver. Direct
    // transfers therefore precede queued deliveries. The unread suffix
    // advances in FIFO order. A withdrawal can unlink any credit.
    Request *unread{};
    index::List<Request> active;

    void enqueue(Request &request, abi::Event &message);
    void remove(Request &request);
};

struct Queue {
    // A credit fits one cache line. Keep the mutable queue header out
    // of its first slot and avoid sharing a line between adjacent slots.
    Request pending[abi::depth];
    abi::Submissions *sq;
    abi::Completions *cq;
    u32 consumed;
    u32 reserved;
    Slots<abi::depth> available;
    vm::MetadataFrame outbox;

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
