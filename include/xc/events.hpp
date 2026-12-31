#pragma once
#include <xc/syscall.hpp>

namespace xc {
using abi::Event;
using abi::Kind;
using abi::Message;
using abi::Ticket;

class EventLoop {
    abi::Submissions *sq_;
    const abi::Completions *cq_;

    u64 submitted() const { return __atomic_load_n(&cq_->submitted, __ATOMIC_ACQUIRE); }

    template <class F> Result<u64> enqueue(F write) {
        const auto tail = sq_->tail;
        if (tail == ~u64{})
            return std::unexpected(Status::limit);
        if (tail - submitted() >= abi::depth)
            return std::unexpected(Status::busy);
        write(sq_->entries[tail % abi::depth]);
        __atomic_store_n(&sq_->tail, tail + 1, __ATOMIC_RELEASE);
        return tail + 1;
    }

  public:
    explicit EventLoop(Rings rings = current_rings())
        : sq_(rings.submissions), cq_(rings.completions) {}

    EventLoop(const EventLoop &) = delete;
    EventLoop &operator=(const EventLoop &) = delete;

    [[nodiscard]] bool pending_submission(Ticket ticket) const {
        return ticket.origin == cq_->thread.id && ticket.sequence > submitted() &&
               ticket.sequence <= sq_->tail;
    }

    // One producer owns the pair. Repeated cookies are valid. Only the
    // ticket identifies this request across retries and reordered replies.
    [[nodiscard]] Result<Ticket> post(Handle port, u64 cookie, const Message &message,
                                      Handle memory = {}, Rights rights = Rights::read) {
        auto position = enqueue(
            [&](abi::Submission &item) { item = {cookie, port, memory, rights, 0, message}; });
        if (!position)
            return std::unexpected(position.error());
        return Ticket{*position, cq_->thread.id};
    }

    // Cancellation and the original request have a single terminal event.
    // A local withdrawal still needs submission. Once admitted, cancellation
    // spends only the original response credit, even if both rings are full.
    [[nodiscard]] Status cancel(Ticket ticket) {
        const auto tail = sq_->tail;
        if (!ticket || ticket.origin != cq_->thread.id || ticket.sequence > tail)
            return Status::missing;
        if (ticket.sequence <= submitted())
            return Status(detail::invoke(abi::Call::cancel, ticket.sequence, ticket.origin));
        auto &entry = sq_->entries[(ticket.sequence - 1) % abi::depth];
        if (entry.action != abi::SubmissionKind::request)
            return Status::missing;
        // Only this producer can enter the kernel on this ring pair.
        entry.action = abi::SubmissionKind::withdrawn;
        __atomic_store_n(&sq_->tail, tail, __ATOMIC_RELEASE);
        return Status::ok;
    }

    // A successful reply consumes the token without another event for
    // this thread. Failure posts rejected_reply with the token and cause.
    [[nodiscard]] Status post_reply(u64 token, Status status = Status::ok,
                                    const Message &message = {}) {
        auto position = enqueue([&](abi::Submission &item) {
            item = {0, {}, {}, {}, 0, message, abi::SubmissionKind::reply, status, token};
        });
        return position ? Status::ok : position.error();
    }

    [[nodiscard]] bool try_pop(Event &event) {
        const auto head = sq_->consumed;
        if (head == __atomic_load_n(&cq_->tail, __ATOMIC_ACQUIRE))
            return false;
        event = cq_->entries[head % abi::depth];
        __atomic_store_n(&sq_->consumed, head + 1, __ATOMIC_RELEASE);
        return true;
    }

    [[nodiscard]] Status flush() {
        auto status = Status(detail::invoke(abi::Call::enter, 0));
        return status == Status::ok && submitted() != sq_->tail ? Status::busy : status;
    }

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
    auto ticket = loop.post(port, 1, message, memory, rights);
    const auto status = ticket ? loop.wait(event) : ticket.error();
    if (status != Status::ok)
        event.status = status;
    else if (event.ticket() != *ticket)
        event.status = Status::conflict;
    return event;
}
} // namespace xc
