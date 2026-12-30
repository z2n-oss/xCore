#pragma once
#include <xc/syscall.hpp>

namespace xc {
using abi::Event;
using abi::Kind;
using abi::Message;

class EventLoop {
    abi::Submissions *sq_;
    const abi::Completions *cq_;

    template <class F> Status enqueue(F write) {
        const u32 tail = sq_->tail;
        if (tail - __atomic_load_n(&cq_->submitted, __ATOMIC_ACQUIRE) >= abi::depth)
            return Status::busy;
        write(sq_->entries[tail % abi::depth]);
        __atomic_store_n(&sq_->tail, tail + 1, __ATOMIC_RELEASE);
        return Status::ok;
    }

  public:
    explicit EventLoop(Rings rings = current_rings())
        : sq_(rings.submissions), cq_(rings.completions) {}

    // Exactly one thread owns each pair of rings. Queuing and reaping are
    // entirely local until the next enter operation.
    [[nodiscard]] Status post(Handle port, u64 cookie, const Message &message, Handle memory = {},
                              Rights rights = Rights::read) {
        return enqueue(
            [&](abi::Submission &item) { item = {cookie, port, memory, rights, 0, message}; });
    }

    // A successful reply consumes the token without another event for
    // this thread. Failure posts rejected_reply with the token and cause.
    [[nodiscard]] Status post_reply(u64 token, Status status = Status::ok,
                                    const Message &message = {}) {
        return enqueue([&](abi::Submission &item) {
            item = {0, {}, {}, {}, 0, message, abi::SubmissionKind::reply, status, token};
        });
    }

    [[nodiscard]] bool try_pop(Event &event) {
        const auto head = sq_->consumed;
        if (head == __atomic_load_n(&cq_->tail, __ATOMIC_ACQUIRE))
            return false;
        event = cq_->entries[head % abi::depth];
        __atomic_store_n(&sq_->consumed, head + 1, __ATOMIC_RELEASE);
        return true;
    }

    [[nodiscard]] Status flush() { return Status(detail::invoke(abi::Call::enter, 0)); }

    [[nodiscard]] Status wait(Event &event, u64 timeout_ms = forever) {
        if (try_pop(event))
            return Status::ok;
        auto status = Status(detail::invoke(abi::Call::enter, 1, timeout_ms));
        if (status != Status::ok)
            return status;
        return try_pop(event) ? Status::ok : Status::invalid;
    }
};

inline Status reply(u64 token, Status status = Status::ok, const Message &message = {}) {
    return Status(detail::invoke(abi::Call::reply, token, u64(status), detail::address(&message)));
}

// For a client thread with no outstanding asynchronous work. Servers use
// EventLoop directly so independent arrivals never get mistaken for replies.
inline Event request(Handle port, const Message &message, Handle memory = {},
                     Rights rights = Rights::read) {
    EventLoop loop;
    Event event{};
    auto status = loop.post(port, 1, message, memory, rights);
    if (status == Status::ok)
        status = loop.wait(event);
    if (status != Status::ok)
        event.status = status;
    else if (event.kind != Kind::response || event.cookie != 1)
        event.status = Status::conflict;
    return event;
}
} // namespace xc
