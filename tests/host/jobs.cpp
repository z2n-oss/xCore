#include "async.hpp"
#include "shell/foreground.hpp"
#include "protocol/command.hpp"
#include "client/command_line.hpp"
#include <initializer_list>
#include <iostream>
#include <stdexcept>

namespace {
using namespace services;

void check(bool value, const char *reason) {
    if (!value)
        throw std::runtime_error(reason);
}

struct Reply {
    unsigned sequence;
    Status status{Status::ok};
};

struct Transport {
    static constexpr Handle manager{41}, terminal{73};
    static constexpr u64 job = (1ull << 42) + 3;
    const Reply *cursor, *end;
    unsigned posts{}, active{}, interrupts{}, watches{}, reconnects{}, cancellations{};

    unsigned attachments{}, job_ticket{1};

    Handle grant{};

    Result<Ticket> post(RequestTarget target, u64, const Message &m, Handle memory, Rights rights) {
        const auto [port, consent] = target;
        const bool launching = port == manager && m.op == u32(ManagerOp::run);
        check(memory == (launching ? grant : Handle{}) && (!memory || rights == Rights::read),
              "replayed or escalated the command grant");
        check(consent == (launching ? abi::Consent::launch : abi::Consent::none),
              "wrong launch consent");
        if (port == terminal) {
            check(m.op == u32(TerminalOp::watch_interrupt), "unexpected terminal operation");
            ++watches;
        } else {
            check(port == manager, "wrong endpoint");
            if (m.op == u32(ManagerOp::run)) {
                check(!posts && m.args[1] == job, "duplicate launch");
            } else if (m.op == u32(ManagerOp::attach)) {
                check(!m.args[0] && m.args[1] == job, "reattached a different job");
                ++attachments;
                job_ticket = posts + 1;
            } else if (m.op == u32(ManagerOp::wait_ready)) {
                check(equal(m.text, "serial") && !m.args[0], "wrong recovery query");
                ++reconnects;
            } else {
                check(m.op == u32(ManagerOp::interrupt) && !m.args[0] && m.args[1] == job,
                      "wrong interrupt target");
                ++interrupts;
            }
        }
        check(posts < 10 && __builtin_popcount(active) < 2, "too many in flight");
        active |= 1u << ++posts;
        return Ticket{posts, 1};
    }

    Status cancel(Ticket ticket) {
        check(ticket.sequence != job_ticket && (active & (1u << ticket.sequence)) &&
                  ticket.origin == 1 && cursor != end,
              "cancelling wrong operation");
        ++cancellations;
        return cursor->status == Status::cancelled ? Status::ok : Status::missing;
    }

    Status flush() { return Status::ok; }

    bool try_pop(Event &) { return false; }

    Status wait_until(Event &event, Deadline alarm) {
        if (cursor != end && !cursor->sequence) {
            const bool outage = cursor++->status == Status::timeout;
            scripted::advance(alarm);
            if (outage)
                scripted::clock_page.uptime_ms += 6000;
            return Status::timeout;
        }
        check(cursor != end && (active & (1u << cursor->sequence)), "missing ticket");
        active &= ~(1u << cursor->sequence);
        event = {};
        event.kind = Kind::response;
        event.correlation = cursor->sequence;
        event.origin = 1;
        event.status = cursor++->status;
        event.message.args[0] = event.correlation == job_ticket ? 19 : 0;
        return Status::ok;
    }
};

void commands() {
    char good[] = "cat \"my file\"\0/tmp";
    auto packet = RunPayload::decode(good, sizeof(good));
    check(packet && equal(packet->directory, "/tmp"), "packed launch");
    auto *cursor = packet->line;
    check(equal(word(cursor), "cat") && equal(*cli::next_word(cursor), "my file") && !*cursor,
          "quoted path");
    char mixed[] = "ab\"cd\"";
    cursor = mixed;
    check(!cli::next_word(cursor), "embedded quote");
    char data[] = "ls\0/tmp";
    for (usize i = 0; i < sizeof(data); ++i)
        check(!RunPayload::decode(data, i), "truncated launch");
    data[3] = 'x';
    check(!RunPayload::decode(data, sizeof(data)), "relative launch directory");
    data[3] = '/';
    data[5] = 0;
    check(!RunPayload::decode(data, sizeof(data)), "trailing directory bytes");
    check(!RunPayload::decode(data, RunPayload::capacity + 1), "oversized launch");
}

void prolonged_outage() {
    const Reply lost[]{{1, Status::peer_closed},
                       {0, Status::timeout},
                       {3, Status::peer_closed},
                       {2, Status::cancelled}};
    Transport first{std::begin(lost), std::end(lost)};
    auto job = message(ManagerOp::run);
    job.args[1] = Transport::job;
    first.grant = Handle{89};
    auto result =
        shell::foreground(first, Transport::manager, Transport::terminal, job, first.grant);
    check(result && result->status == Status::interrupted && first.attachments == 1 &&
              !first.active && first.cursor == first.end,
          "outage did not drain the watch");

    const Reply resumed[]{{1}, {2, Status::cancelled}};
    Transport next{std::begin(resumed), std::end(resumed)};
    auto attach = message(ManagerOp::attach);
    attach.args[1] = Transport::job;
    result = shell::foreground(next, Transport::manager, Transport::terminal, attach);
    check(result && result->status == Status::ok && result->code == 19 && next.attachments == 1 &&
              !next.active && next.cursor == next.end,
          "explicit reattachment replayed a launch");
}

void scenario(std::initializer_list<Reply> script, shell::Stop expected, unsigned cancellations,
              unsigned watches = 1, unsigned reconnects = 0, unsigned attachments = 0) {
    Transport transport{script.begin(), script.end()};
    auto launch = message(ManagerOp::run);
    launch.args[1] = Transport::job;
    auto result = shell::foreground(transport, Transport::manager, Transport::terminal, launch);
    check(result && result->code == 19 && result->stop == expected, "wrong job outcome");
    check(transport.cursor == transport.end && !transport.active &&
              transport.interrupts == unsigned(expected != shell::Stop::none) &&
              transport.cancellations == cancellations && transport.watches == watches &&
              transport.reconnects == reconnects && transport.attachments == attachments,
          "outstanding request or stale interrupt");
}
} // namespace

int main() try {
    using shell::Stop;
    commands();
    prolonged_outage();
    scenario({{1}, {2, Status::cancelled}}, Stop::none, 1);
    scenario({{1}, {2}}, Stop::none, 1);
    scenario({{2}, {3}, {1}}, Stop::interrupt, 0);
    scenario({{2}, {1}, {3, Status::missing}}, Stop::interrupt, 1);
    scenario({{2, Status::peer_closed}, {3}, {4}, {5}, {1}}, Stop::interrupt, 0, 2, 1);
    scenario({{2, Status::peer_closed}, {1}, {3}}, Stop::none, 1, 1, 1);
    scenario({{2, Status::peer_closed}, {3, Status::timeout}, {4}, {1}}, Stop::console_lost, 0, 1,
             1);
    scenario({{2, Status::peer_closed}, {3, Status::unavailable}, {4}, {1}}, Stop::console_lost, 0,
             1, 1);
    scenario({{1, Status::peer_closed}, {0}, {3}, {2, Status::cancelled}}, Stop::none, 1, 1, 0, 1);
    scenario({{1, Status::peer_closed}, {0}, {3, Status::peer_closed}, {0}, {2}, {5}, {4}},
             Stop::interrupt, 0, 1, 0, 2);
    // Ctrl+C remains live during attachment backoff. A disconnect during
    // serial reattachment may retry the query without losing the job.
    scenario({{1, Status::peer_closed}, {2}, {3}, {0}, {4}}, Stop::interrupt, 0, 1, 0, 1);
    scenario(
        {{2, Status::peer_closed}, {3, Status::peer_closed}, {0}, {4}, {1}, {5, Status::cancelled}},
        Stop::none, 1, 2, 2);
    std::cout << "Foreground request ordering and terminal recovery passed\n";
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
