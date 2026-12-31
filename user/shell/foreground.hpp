#pragma once
#include "client/lifecycle.hpp"
#include "protocol/terminal.hpp"
#include <xc/text.hpp>

namespace shell {
using namespace services;

enum class Stop { none, interrupt, console_lost };

struct Outcome {
    Status status{};
    u32 vector{};
    u64 code{}, ip{}, address{};
    Stop stop{};
};

// One launch and at most one auxiliary request own the shell ring. Only
// the launch can report an exit. On a transport failure the session ends,
// allowing init to detach the job and the kernel to retire its tickets.
[[nodiscard]] Result<Outcome> foreground(auto &loop, Handle manager, Handle terminal,
                                         const Message &launch) {
    enum class Await { input, ready, stop };
    auto run = loop.post(manager, 0, launch);
    if (!run)
        return std::unexpected(run.error());
    Ticket active = *run, pending{};
    Await next = Await::input;
    Outcome result;
    while (active || pending) {
        if (!pending && result.stop == Stop::none) {
            auto watch = loop.post(terminal, 0, message(TerminalOp::watch_interrupt));
            if (!watch)
                return std::unexpected(watch.error());
            pending = *watch;
            next = Await::input;
        }
        Event event;
        if (const auto rc = loop.wait(event); rc != Status::ok)
            return std::unexpected(rc);
        if (stopping(event))
            return std::unexpected(Status::cancelled);
        const auto ticket = event.ticket();
        if (!ticket)
            return std::unexpected(Status::invalid);
        if (ticket == active) {
            active = {};
            const auto &exit = event.message;
            result = {event.status, exit.op, exit.args[0], exit.args[1], exit.args[2], result.stop};
            if (pending && next == Await::input) {
                const auto status = loop.cancel(pending);
                if (status != Status::ok && status != Status::missing)
                    return std::unexpected(status);
            }
            continue;
        }
        if (ticket != pending)
            return std::unexpected(Status::invalid);
        pending = {};
        if (next == Await::stop) {
            if (event.status != Status::ok && event.status != Status::missing)
                return std::unexpected(event.status);
            continue;
        }
        if (!active || (next == Await::ready && event.status == Status::ok))
            continue;
        if (next == Await::input && event.status == Status::peer_closed) {
            // A replacement can accept input only after its ready handshake.
            // The manager bounds this wait even when serial keeps failing.
            auto query = message(ManagerOp::wait_ready);
            copy_string(query.text, sizeof(query.text), "serial");
            auto ready = loop.post(manager, 0, query);
            if (!ready)
                return std::unexpected(ready.error());
            pending = *ready;
            next = Await::ready;
            continue;
        }
        result.stop = event.status == Status::ok ? Stop::interrupt : Stop::console_lost;
        auto stop = message(ManagerOp::interrupt);
        stop.args[1] = launch.args[1];
        auto sent = loop.post(manager, 0, stop);
        if (!sent)
            return std::unexpected(sent.error());
        pending = *sent;
        next = Await::stop;
    }
    return result;
}
} // namespace shell
