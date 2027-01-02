#pragma once
#include <xc/events.hpp>
#include <xc/launch.hpp>
#include <xc/memory.hpp>
#include <xc/objects.hpp>

namespace subjects {
using namespace xc;
using namespace xc::abi;

// Only the test root has issuance rights. This value in the launch
// context is an expectation, never evidence for the kernel.
struct Probe {
    Subject expected;
};

inline int child(const Initial &env) {
    Probe probe{};
    memcpy(&probe, &env + 1, sizeof(probe));
    if (!probe.expected || current_subject() != probe.expected || env.authority ||
        create_port() != std::unexpected(Status::denied))
        return 1;
    const auto root = env.handles[0];
    if (!root)
        return 0;

    auto switched = request({root, Consent::issue}, {});
    const Subject next{switched.message.args[0]};
    if (switched.status != Status::ok || !next || probe.expected == next ||
        current_subject() != next)
        return 2;
    auto copy = fork_process();
    if (!copy)
        return 3;
    if (!*copy)
        exit_process(current_subject() == next ? 0 : 4);
    auto done = wait_process(*copy);
    if (!done || done->code || done->vector != -1)
        return 5;
    return request({root, Consent::launch}, {}).status == Status::ok ? 0 : 6;
}

inline bool exercise(Launch spec, Result<u64> submit(const Launch &)) {
    auto port = create_port(true);
    if (!port || current_subject() != Subject{})
        return false;

    EventLoop loop;
    Event event{};
    const auto take = [&](Kind kind, u64 source) {
        return loop.wait(event, 2000) == Status::ok && event.kind == kind &&
               (!source || event.source == source) && event.status == Status::ok &&
               (kind != Kind::exited || !event.message.args[0]);
    };
    const auto &env = environment();
    if (!loop.post({port->get(), Consent::issue}, 0, {}) || !take(Kind::request, env.pid))
        return false;
    const auto abandoned = reserve_subject(env.authority);
    const auto reserved = reserve_subject(env.authority);
    if (!abandoned || !reserved || *abandoned == *reserved ||
        issue_subject(env.authority, event.token(), {}, *abandoned) !=
            std::unexpected(Status::conflict))
        return false;
    const auto original = issue_subject(env.authority, event.token(), {}, *reserved);
    if (!original || !*original || request_subject(event.token()) != Subject{} ||
        reply(event.token()) != Status::ok || !take(Kind::response, 0) ||
        current_subject() != original)
        return false;

    Probe probe{*original};
    spec.context = Input<u8>::from(reinterpret_cast<const u8 *>(&probe), sizeof(probe));
    spec.grants[0] = {port->get(), Rights::send, 17};
    auto client = submit(spec);
    auto next = reserve_subject(env.authority);
    if (!client || !take(Kind::started, *client) || !take(Kind::request, *client) ||
        request_subject(event.token()) != original || !next ||
        reserve_subject({}) != std::unexpected(Status::denied) ||
        issue_subject({}, event.token(), *original, *next) != std::unexpected(Status::denied) ||
        issue_subject(env.authority, event.token(), *original, *reserved) !=
            std::unexpected(Status::conflict) ||
        issue_subject(env.authority, event.token(), {}, *next) != std::unexpected(Status::conflict))
        return false;
    auto changed = issue_subject(env.authority, event.token(), *original, *next);
    if (!changed || *changed == *original || request_subject(event.token()) != original)
        return false;
    Message answer{};
    answer.args[0] = changed->revision;
    if (reply(event.token(), Status::ok, answer) != Status::ok || !take(Kind::forked, 0) ||
        !take(Kind::exited, event.source) || !take(Kind::request, *client))
        return false;

    // A busy listener fails after the draft is ready. Rollback must
    // preserve the one-use delegation and the original reply credit.
    const auto token = event.token();
    spec.on_behalf = token;
    spec.grants[0] = {};
    probe.expected = *changed;
    spec.listen = port->get();
    if (submit(spec) != std::unexpected(Status::busy))
        return false;
    spec.listen = {};
    auto delegated = submit(spec);
    return delegated && submit(spec) == std::unexpected(Status::denied) &&
           request_subject(token) == changed && take(Kind::started, *delegated) &&
           take(Kind::exited, *delegated) && reply(token) == Status::ok &&
           request_subject(token) == std::unexpected(Status::denied) &&
           take(Kind::exited, *client) && current_subject() == original;
}
} // namespace subjects
