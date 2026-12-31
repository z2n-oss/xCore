#pragma once
#include "lifecycle.hpp"
#include "protocol/manager.hpp"
#include "protocol/startup.hpp"
#include <xc/deadline.hpp>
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

inline abi::Message unit_row(const Lifecycle &services, u32 i, u64 now) {
    if (i >= services.catalog.count())
        return {};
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
        for (auto bits = unit.after; bits; bits &= bits - 1) {
            const auto j = __builtin_ctz(bits);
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
        Deadline deadline{};
        u64 previous{};
        bool require_ready{};
    };

    static constexpr u64 timeout = 15000;
    Pending pending_[capacity]{};
    u32 active_{};

    abi::ReplyToken release(u32 i) {
        active_ &= ~(1u << i);
        return std::exchange(pending_[i], {}).token;
    }

  public:
    Controls() = default;
    Controls(const Controls &) = delete;
    Controls &operator=(const Controls &) = delete;

    [[nodiscard]] Status submit(Lifecycle &services, u32 i, const abi::Event &event, u64 now) {
        if (i >= services.catalog.count() || !event.token())
            return Status::invalid;
        if (services.shutting_down())
            return Status::conflict;
        if (active_ & (1u << i))
            return Status::busy;
        const auto op = ManagerOp(event.message.op);
        u64 previous = 0;
        if (op == ManagerOp::wait_ready) {
            const auto pid = event.message.args[0];
            if (pid >> 63 || services.unit(i).type != Type::daemon)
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
            if (const auto rc = services.command(i, command, now); rc != Status::ok)
                return rc;
        }
        pending_[i] = {event.token(), Deadline::after(now, timeout), previous,
                       op == ManagerOp::wait_ready};
        active_ |= 1u << i;
        return Status::ok;
    }

    template <class Complete> u64 poll(const Lifecycle &services, u64 now, Complete complete) {
        u64 delay = forever;
        for (auto bits = active_; bits; bits &= bits - 1) {
            const auto i = __builtin_ctz(bits);
            const auto &s = services.instance(i);
            const auto &pending = pending_[i];
            const bool waiting =
                s.state == State::stopping || s.state == State::backoff ||
                s.state == State::starting ||
                (s.state == State::running &&
                 (s.pid == pending.previous || services.unit(i).type != Type::daemon));
            const auto remaining = pending.deadline.remaining(now);
            if (waiting && remaining) {
                delay = min(delay, remaining);
                continue;
            }
            const auto status = waiting ? Status::timeout
                                : pending.require_ready && s.state != State::running
                                    ? Status::peer_closed
                                    : Status::ok;
            complete(release(i), status, i);
        }
        return delay;
    }

    template <class Cancel> void clear(Cancel cancel) {
        while (active_)
            cancel(release(__builtin_ctz(active_)));
    }
};
} // namespace supervision
