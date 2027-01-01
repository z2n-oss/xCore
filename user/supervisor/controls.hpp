#pragma once
#include "lifecycle.hpp"
#include "protocol/manager.hpp"
#include "protocol/startup.hpp"
#include <xc/memory.hpp>
#include <utility>

namespace supervision {
using services::Badge;
using services::ManagerOp;

inline bool can_control(const Lifecycle &services, u64 pid, u32 badge) {
    const auto &shell = services.instance(services.catalog.shell());
    return pid && pid == shell.pid && badge == u32(Badge::control) &&
           shell.state == State::running && !services.shutting_down();
}

inline abi::Message unit_row(const Lifecycle &services, u64 cursor, u64 now) {
    if (cursor >= services.catalog.count())
        return {};
    const auto i = u32(cursor);
    const auto &unit = services.unit(i);
    const auto &s = services.instance(i);
    abi::Message out{};
    Text<abi::max_text> row;
    row.append(unit.name)
        .append("  ")
        .append(label(unit.type))
        .append("  ")
        .append(label(s.state))
        .append("  last=")
        .append(label(s.last));
    if (s.last == Cause::fault)
        row.append(" vector=").decimal(s.code);
    else if (s.last == Cause::launch)
        row.append(" (").append(describe(Status(s.code))).append(')');
    else if (s.code)
        row.append(" code=").decimal(u32(s.code));
    if (s.state == State::waiting) {
        for (auto j : services.catalog.after(i)) {
            if (!services.satisfied(j)) {
                row.append(" waiting_for=").append(services.unit(j).name);
                break;
            }
        }
    }
    if (s.deadline != forever)
        row.append(" next_ms=").decimal(s.deadline > now ? s.deadline - now : 0);
    copy_string(out.text, sizeof(out.text), row.c_str());
    out.length = row.size();
    out.op = i + 1;
    out.args[0] = s.pid;
    out.args[1] = s.runs;
    out.args[2] = (u64(s.failures) << 32) | s.restarts;
    out.args[3] = s.kills;
    return out;
}

// A control reply belongs to one shell incarnation. Timeouts end the wait
// without undoing the requested change to the service.
class Controls {
    struct Pending {
        abi::ReplyToken token{};
        u64 started_ms{};
        u64 previous{};
        bool require_ready{};
        u32 next{};
    };

    static constexpr u64 timeout = 15000;
    static constexpr u32 end = ~u32{};
    Lifecycle &services_;
    Storage<Pending> pending_;
    u32 active_{end};

    explicit Controls(Lifecycle &services) : services_(services) {}

    abi::ReplyToken release(u32 &link) {
        const auto entry = std::exchange(pending_.get()[link], {});
        link = entry.next;
        return entry.token;
    }

  public:
    [[nodiscard]] static Result<Controls> create(Lifecycle &services) {
        Controls controls(services);
        controls.pending_ = records<Pending>(services.catalog.count());
        if (!controls.pending_)
            return std::unexpected(Status::no_memory);
        return controls;
    }

    Controls(Controls &&) = default;
    Controls(const Controls &) = delete;
    Controls &operator=(const Controls &) = delete;

    [[nodiscard]] Status submit(u32 i, const abi::Event &event, u64 now, auto cancel) {
        if (i >= services_.catalog.count() || !event.token())
            return Status::invalid;
        if (services_.shutting_down())
            return Status::conflict;
        auto &slot = pending_.get()[i];
        const auto op = ManagerOp(event.message.op);
        if (slot.token) {
            // Only the active shell submits controls. A withdrawn watch can
            // leave a token here after the kernel has released the ticket.
            // Replace the same subscription without repeating a command or
            // resetting the deadline. Shell exit clears every subscription.
            if (!slot.require_ready || op != ManagerOp::wait_ready ||
                slot.previous != event.message.args[0])
                return Status::busy;
            cancel(std::exchange(slot.token, event.token()));
            return Status::ok;
        }
        u64 previous = 0;
        if (op == ManagerOp::wait_ready) {
            const auto pid = event.message.args[0];
            if (pid >> 63 || services_.unit(i).type != Type::daemon)
                return Status::invalid;
            previous = pid;
        } else {
            Command command;
            switch (op) {
            case ManagerOp::unit_start:
                command = Command::start;
                break;
            case ManagerOp::unit_stop:
                command = Command::stop;
                break;
            case ManagerOp::unit_restart:
                command = Command::restart;
                break;
            default:
                return Status::unsupported;
            }
            if (const auto rc = services_.command(i, command, now); rc != Status::ok)
                return rc;
        }
        slot = {event.token(), now, previous, op == ManagerOp::wait_ready, active_};
        active_ = i;
        return Status::ok;
    }

    template <class Complete> u64 poll(u64 now, Complete complete) {
        u64 delay = forever;
        // Only active controls are linked. No event-loop allocation
        // or scan over idle units is needed to expire a waiter.
        auto *link = &active_;
        while (*link != end) {
            const auto i = *link;
            const auto &s = services_.instance(i);
            auto &pending = pending_.get()[i];
            const bool waiting =
                s.state == State::stopping || s.state == State::backoff ||
                s.state == State::starting ||
                (s.state == State::running &&
                 (s.pid == pending.previous || services_.unit(i).type != Type::daemon));
            const auto elapsed = now - pending.started_ms;
            const auto remaining = elapsed < timeout ? timeout - elapsed : 0;
            if (waiting && remaining) {
                delay = min(delay, remaining);
                link = &pending.next;
                continue;
            }
            const auto status = waiting ? Status::timeout
                                : pending.require_ready && s.state != State::running
                                    ? Status::unavailable
                                    : Status::ok;
            complete(release(*link), status, i);
        }
        return delay;
    }

    template <class Cancel> void clear(Cancel cancel) {
        while (active_ != end)
            cancel(release(active_));
    }
};
} // namespace supervision
