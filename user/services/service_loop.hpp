#pragma once
#include <xc/events.hpp>

namespace services {
using namespace xc;

struct NativeEvents : EventLoop {
    static Deadline deadline(u64 delay) { return Deadline::after(delay); }

    static bool expired(Deadline limit) { return !limit.remaining_ns(); }

    static Status immediate(abi::ReplyToken token, Status status, const Message &message) {
        return reply(token, status, message);
    }
};

// An event can complete several older operations, even more than a ring
// holds. Drain the prefix on pressure. If a full completion ring prevents
// that drain, send only the as-yet unqueued reply directly.
template <class Transport = NativeEvents> class ServiceLoop {
    Transport events_;
    Status error_{Status::ok};

    [[gnu::cold]] Status retry(abi::ReplyToken token, Status status, const Message &message) {
        auto rc = events_.flush();
        if (rc == Status::ok)
            rc = events_.post_reply(token, status, message);
        if (rc != Status::busy)
            return rc;
        rc = events_.immediate(token, status, message);
        return rc == Status::denied ? Status::ok : rc;
    }

  public:
    ServiceLoop() = default;

    explicit ServiceLoop(Transport events) : events_(static_cast<Transport &&>(events)) {}

    ServiceLoop(const ServiceLoop &) = delete;
    ServiceLoop &operator=(const ServiceLoop &) = delete;

    // The first transport failure terminates the next wait or final flush.
    // A revoked token means that the client has already left.
    void respond(abi::ReplyToken token, Status status = Status::ok, const Message &message = {}) {
        if (error_ != Status::ok) [[unlikely]]
            return;
        const auto rc = events_.post_reply(token, status, message);
        if (rc != Status::ok) [[unlikely]]
            error_ = rc == Status::busy ? retry(token, status, message) : rc;
    }

    [[nodiscard]] Result<abi::Ticket> post(Handle port, const Message &message) {
        if (error_ != Status::ok)
            return std::unexpected(error_);
        auto result = events_.post(port, 0, message);
        if (!result && result.error() == Status::busy && events_.flush() == Status::ok)
            result = events_.post(port, 0, message);
        return result;
    }

    [[nodiscard]] Status flush() { return error_ == Status::ok ? events_.flush() : error_; }

    [[nodiscard]] Status wait(Event &event, u64 timeout = forever) {
        if (error_ != Status::ok)
            return error_;
        const auto limit = events_.deadline(timeout);
        for (;;) {
            const auto rc = events_.wait_until(event, limit);
            if (rc != Status::ok || event.kind != Kind::rejected_reply)
                return rc;
            if (event.status != Status::denied)
                return Status::invalid;
            if (events_.expired(limit))
                return Status::timeout;
        }
    }
};
} // namespace services
