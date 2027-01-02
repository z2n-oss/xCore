#pragma once
#include "task.hpp"
#include <xc/events.hpp>
#include <xc/objects.hpp>

namespace xc::async {
// Each outstanding operation lives in its suspended coroutine. Request
// buffers stay with their owner and hold the response after the exchange.
template <class Loop> class Executor {
    struct Pending {
        Pending *next{};
        detail::Frame *owner{};
        Message *message{};
        Ticket ticket{};
        Deadline until;
        Status status{Status::ok};
    };

    Loop &loop_;
    detail::Frame *root_{};
    Pending *pending_{};
    Deadline limit_;
    Status failure_{};
    unsigned requests_{};
    bool dirty_{};

    struct [[nodiscard]] Operation {
        Executor &driver;
        Pending state;
        Handle port{}, memory{};
        Rights rights{Rights::read};
        abi::Consent consent{};
        u64 cookie{};

        static bool await_ready() { return false; }

        template <class Promise> bool await_suspend(std::coroutine_handle<Promise> task) {
            return driver.suspend(*this, task.promise());
        }

        Status await_resume() const { return state.status; }
    };

    bool suspend(Operation &op, detail::Frame &owner) {
        auto &item = op.state;
        if (!root_ || owner.cancelled()) {
            item.status = Status::cancelled;
            return false;
        }
        if (!limit_.remaining_ns()) {
            stop(Status::timeout);
            item.status = Status::timeout;
            return false;
        }
        if (!item.until.remaining_ns()) {
            item.status = item.message ? Status::timeout : Status::ok;
            return false;
        }
        if (item.message) {
            if (requests_ == abi::depth) {
                item.status = Status::busy;
                return false;
            }
            auto sent =
                loop_.post({op.port, op.consent}, op.cookie, *item.message, op.memory, op.rights);
            if (!sent) {
                item.status = sent.error();
                return false;
            }
            item.ticket = *sent;
            ++requests_;
            dirty_ = true;
        }
        item.owner = &owner;
        item.next = pending_;
        pending_ = &item;
        auto &wake = detail::active->wake;
        wake = min(wake, item.until.absolute_ns());
        return true;
    }

    static void finish(Pending *&link) {
        auto &item = *link;
        link = item.next;
        detail::active->push(*item.owner);
    }

    // A cancelled request keeps its credit until the original response
    // arrives. This includes a local withdrawal and a queued late reply.
    void expire(detail::Context &context) {
        context.wake = forever;
        for (auto **link = &pending_; *link;) {
            auto &item = **link;
            if (item.status == Status::ok) {
                const bool cancelled = item.owner->cancelled();
                if (cancelled || !item.until.remaining_ns()) {
                    if (cancelled)
                        item.status = Status::cancelled;
                    if (!item.ticket) {
                        finish(*link);
                        continue;
                    }
                    if (!cancelled)
                        item.status = Status::timeout;
                    const auto status = loop_.cancel(item.ticket);
                    if (status != Status::ok && status != Status::missing)
                        stop(status);
                } else {
                    context.wake = min(context.wake, item.until.absolute_ns());
                }
            }
            link = &item.next;
        }
    }

    void dispatch(Event &event, auto &other) {
        UniqueHandle grant{std::exchange(event.memory, {})};
        if (auto ticket = event.ticket()) {
            for (auto **link = &pending_; *link; link = &(*link)->next) {
                auto &item = **link;
                if (item.ticket != ticket)
                    continue;
                --requests_;
                if (item.until.finite() && item.until.absolute_ns() == detail::active->wake)
                    detail::active->wake = 0;
                // A CQ entry may already be visible when the kernel
                // observes the deadline. The buffer stays unchanged on a
                // local timeout, even when there is no ticket left to cancel.
                if (item.status == Status::ok && !item.until.remaining_ns())
                    item.status = Status::timeout;
                if (item.status == Status::ok) {
                    *item.message = event.message;
                    item.status = event.status;
                }
                finish(*link);
                return;
            }
        }
        stop(other(event, std::move(grant)));
    }

    void drive(detail::Context &context, auto &other) {
        while (context.first || pending_) {
            if (failure_ == Status::ok && !limit_.remaining_ns())
                stop(Status::timeout);
            // Run one generation of ready work. Children submitted together
            // share an enter. A stream of runnable work cannot starve the CQ.
            if (auto *last = context.last) {
                for (;;) {
                    const bool end = context.first == last;
                    context.step();
                    if (end)
                        break;
                }
            }
            if (pending_ && !Deadline::at_ns(context.wake).remaining_ns())
                expire(context);
            if (!pending_)
                continue;
            Event event;
            if (context.first) {
                if (dirty_) {
                    auto status = loop_.flush();
                    dirty_ = status == Status::busy;
                    if (!dirty_)
                        stop(status);
                }
                if (!loop_.try_pop(event))
                    continue;
            } else {
                // Waiting submits the available prefix. Never discard a
                // partially submitted suffix on backpressure.
                auto alarm = Deadline::at_ns(
                    min(context.wake, failure_ == Status::ok ? limit_.absolute_ns() : forever));
                auto status = loop_.wait_until(event, alarm);
                if (status == Status::timeout)
                    continue;
                if (status != Status::ok) {
                    stop(status);
                    continue;
                }
                dirty_ = false;
            }
            dispatch(event, other);
        }
    }

  public:
    explicit Executor(Loop &loop) : loop_(loop) {}

    Executor(const Executor &) = delete;
    Executor &operator=(const Executor &) = delete;

    void stop(Status reason = Status::cancelled) {
        if (root_ && reason != Status::ok && failure_ == Status::ok) {
            failure_ = reason;
            detail::active->stop(*root_);
        }
    }

    [[nodiscard]] auto exchange(RequestTarget target, Message &in_out, Deadline until = {},
                                Handle memory = {}, Rights rights = Rights::read, u64 cookie = 0) {
        return Operation{*this,       {.message = &in_out, .until = until},
                         target.port, memory,
                         rights,      target.consent,
                         cookie};
    }

    [[nodiscard]] auto sleep_until(Deadline until) { return Operation{*this, {.until = until}}; }

    template <unsigned Slots, usize Bytes, class Factory, class Events>
    auto run(Factory make, Events other, Deadline until = {}) -> typename decltype(make())::Output {
        if (detail::active)
            return std::unexpected(Status::busy);
        if (!until.remaining_ns())
            return std::unexpected(Status::timeout);
        detail::Binding<Slots, Bytes> scope;
        auto task = make();
        if (!task.frame_)
            return std::unexpected(Status::no_memory);
        limit_ = until;
        failure_ = Status::ok;
        dirty_ = false;
        root_ = task.frame_;
        scope.context.push(*root_);
        drive(scope.context, other);
        root_ = nullptr;
        if (failure_ != Status::ok)
            return std::unexpected(failure_);
        if (!until.remaining_ns())
            return std::unexpected(Status::timeout);
        return task.take();
    }
};
} // namespace xc::async
