#pragma once
#include "arch/x86_64/platform.hpp"
#include "index/list.hpp"
#include "index/slots.hpp"
#include <xc/abi.hpp>

namespace kernel {
struct Process;
struct Thread;

inline constexpr usize inbox_size = abi::depth * arch::max_cpus;

struct Delivery;

// Each accepted call belongs to one origin slot and the target's list of
// outstanding calls. Only requests still in the inbox hold a delivery.
struct Request {
    Thread *origin;
    Process *target;
    abi::ReplyToken token;
    u64 cookie, position;
    Delivery *delivery;
    index::Links<Request> links;
};

struct Delivery {
    abi::Event event;
    Request *request;
    index::Links<Delivery> links;
};

static_assert(sizeof(Request) == 72 && sizeof(Delivery) == sizeof(abi::Event) + 3 * sizeof(void *));

struct Mailbox {
    usize waiting{};
    index::List<Delivery> queued;
    index::List<Request> active;

    abi::Event &enqueue(Request &r);
    void remove(Delivery &message);
};

struct Queue {
    abi::Submissions *sq;
    abi::Completions *cq;
    u32 consumed;
    u32 reserved;
    Slots<abi::depth> available;
    Request pending[abi::depth];
    bool refresh();
    bool room(u32 count = 1) const;

    bool idle() const { return !reserved && consumed == cq->tail; }
};
} // namespace kernel
