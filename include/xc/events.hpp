#pragma once
#include <xc/syscall.hpp>

namespace xc {
using abi::Event;
using abi::Kind;
using abi::Message;
using abi::ReplyToken;
using abi::Ticket;

// Consent is explicit at the destination of this one request. Ordinary
// callers pass a handle, which permits neither a launch nor a switch.
struct RequestTarget {
    Handle port;
    abi::Consent consent;

    constexpr RequestTarget(Handle port, abi::Consent consent = {})
        : port(port), consent(consent) {}
};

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

    Status wait_empty(Event &event, abi::EnterMode mode, u64 time) {
        auto status = Status(detail::invoke(abi::Call::enter, u64(mode), time));
        if (status != Status::ok)
            return status;
        return try_pop(event) ? Status::ok : Status::invalid;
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
    [[nodiscard]] Result<Ticket> post(RequestTarget target, u64 cookie, const Message &message,
                                      Handle memory = {}, Rights rights = Rights::read) {
        auto position = enqueue([&](abi::Submission &item) {
            item.cookie = cookie;
            item.port = target.port;
            item.memory = memory;
            item.rights = rights;
            item.consent = target.consent;
            item.message = message;
            item.action = abi::SubmissionKind::request;
            item.status = Status::ok;
            item.token = {};
        });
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
    [[nodiscard]] Status post_reply(ReplyToken token, Status status = Status::ok,
                                    const Message &message = {}) {
        auto position = enqueue([&](abi::Submission &item) {
            item.cookie = 0;
            item.port = {};
            item.memory = {};
            item.rights = Rights::none;
            item.consent = abi::Consent::none;
            item.message = message;
            item.action = abi::SubmissionKind::reply;
            item.status = status;
            item.token = token;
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
        auto status = Status(detail::invoke(abi::Call::enter, u64(abi::EnterMode::flush)));
        return status == Status::ok && submitted() != sq_->tail ? Status::busy : status;
    }

    [[nodiscard]] Status wait(Event &event, u64 timeout_ms = forever) {
        return try_pop(event) ? Status::ok
                              : wait_empty(event, abi::EnterMode::wait_for,
                                           monotonic::milliseconds(timeout_ms));
    }

    // Enter even if a completion is already available. Callers that have
    // drained the CQ can also avoid another inspection before submitting.
    [[nodiscard]] Status submit_and_wait(Event &event, Deadline deadline) {
        return wait_empty(event, abi::EnterMode::wait, deadline.absolute_ns());
    }

    [[nodiscard]] Status wait_until(Event &event, Deadline deadline) {
        return try_pop(event) ? Status::ok : submit_and_wait(event, deadline);
    }

    // An exclusive call never drains independent events. Refuse work in
    // either ring before posting. The kernel also checks reserved credits.
    // Timeout retires the ticket. It cannot revoke an already delivered
    // grant or undo work the peer has started.
    [[nodiscard]] Event call(RequestTarget target, const Message &message, Handle memory = {},
                             Rights rights = Rights::read, Deadline until = {}) {
        Event event{};
        event.kind = Kind::response;
        if (sq_->tail != submitted() ||
            sq_->consumed != __atomic_load_n(&cq_->tail, __ATOMIC_ACQUIRE)) {
            event.status = Status::busy;
            return event;
        }
        auto ticket = post(target, 0, message, memory, rights);
        if (!ticket) {
            event.status = ticket.error();
            return event;
        }
        auto status = Status(
            detail::invoke(abi::Call::enter, u64(abi::EnterMode::call), until.absolute_ns()));
        if (status != Status::ok) {
            // No ticket has escaped. Roll back only a refused prefix.
            if (pending_submission(*ticket)) {
                __atomic_store_n(&sq_->tail, ticket->sequence - 1, __ATOMIC_RELEASE);
            } else if (status == Status::timeout) {
                // Cancellation publishes the one terminal event synchronously.
                // A racing response may have published it first.
                const auto retired = cancel(*ticket);
                Event terminal;
                if ((retired != Status::ok && retired != Status::missing) || !try_pop(terminal) ||
                    terminal.ticket() != *ticket)
                    status = Status::conflict;
            }
            event.status = status;
        } else if (!try_pop(event) || event.ticket() != *ticket) {
            event.status = Status::conflict;
        }
        return event;
    }
};

inline Status reply(ReplyToken token, Status status = Status::ok, const Message &message = {}) {
    return Status(detail::invoke(abi::Call::reply, token.origin, token.value,
                                 detail::address(&message), u64(status)));
}

// For a client thread with no outstanding asynchronous work. Servers use
// EventLoop directly so independent arrivals never get mistaken for replies.
inline Event request(RequestTarget target, const Message &message, Handle memory = {},
                     Rights rights = Rights::read, Deadline until = {}) {
    return EventLoop{}.call(target, message, memory, rights, until);
}
} // namespace xc
