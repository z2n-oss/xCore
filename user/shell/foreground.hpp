#pragma once
#include "client/lifecycle.hpp"
#include "protocol/terminal.hpp"
#include <xc/async/executor.hpp>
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

using async::Task;

// A reconnect may only attach to the same job, query readiness, or
// repeat an interrupt for that exact identity. Never replay a launch.
struct Foreground {
    Handle manager, terminal;
    JobId id;
    Handle command;

    Task<Result<>> manage(auto &exec, Message &packet, ManagerOp op) const {
        Reconnect reconnect;
        for (;;) {
            const auto consent = op == ManagerOp::run ? abi::Consent::launch : abi::Consent::none;
            if (op == ManagerOp::run)
                op = ManagerOp::attach; // the caller supplied the initial launch
            else {
                packet = message(op);
                if (op == ManagerOp::wait_ready)
                    copy_string(packet.text, sizeof(packet.text), "serial");
                else
                    packet.args[1] = id.value;
            }
            auto rc = co_await exec.exchange({manager, consent}, packet, {},
                                             consent == abi::Consent::launch ? command : Handle{});
            if (rc == Status::ok)
                co_return Result<>{};
            if (rc != Status::peer_closed)
                co_return std::unexpected(rc);
            auto retry = reconnect.next();
            if (!retry)
                co_return std::unexpected(Status::interrupted);
            if (auto status = co_await exec.sleep_until(*retry); status != Status::ok)
                co_return std::unexpected(status);
        }
    }

    Task<Result<Stop>> watch(auto &exec) const {
        auto action = Stop::interrupt;
        Message packet;
        for (;;) {
            packet = message(TerminalOp::watch_interrupt);
            auto status = co_await exec.exchange(terminal, packet);
            if (status == Status::ok)
                break;
            if (status == Status::peer_closed) {
                auto ready = co_await manage(exec, packet, ManagerOp::wait_ready);
                if (ready)
                    continue;
                status = ready.error();
            }
            if (status == Status::cancelled)
                co_return Stop::none;
            action = Stop::console_lost;
            break;
        }
        auto stopped = co_await manage(exec, packet, ManagerOp::interrupt);
        if (!stopped && stopped.error() != Status::missing && stopped.error() != Status::cancelled)
            exec.stop(stopped.error());
        co_return action;
    }

    Task<Result<Outcome>> control(auto &exec, Message &job) const {
        // Interrupt acknowledgement does not resolve an exit ticket.
        auto [exit, stop] = co_await async::join(manage(exec, job, ManagerOp(job.op)), watch(exec),
                                                 async::Finish::primary);
        if (!stop && stop.error() != Status::cancelled)
            co_return std::unexpected(stop.error());
        co_return Outcome{
            exit ? Status::ok : exit.error(), job.op, job.args[0], job.args[1], job.args[2],
            stop ? *stop : Stop::none};
    }
};

[[nodiscard]] Result<Outcome> foreground(auto &loop, Handle manager, Handle terminal, Message &job,
                                         Handle memory = {}) {
    async::Executor exec(loop);
    const Foreground command{manager, terminal, JobId{job.args[1]}, memory};
    return exec.template run<4, 768>([&] { return command.control(exec, job); }, ClientEvents{});
}
} // namespace shell
