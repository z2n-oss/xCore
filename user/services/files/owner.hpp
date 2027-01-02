#pragma once
#include "transport.hpp"
#include "backing.hpp"
#include "client/civil_time.hpp"
#include "client/lifecycle.hpp"
#include "protocol/fault.hpp"
#include <xc/calendar.hpp>

namespace services::fs {
// A disk owner services one prefix at a time. This permits exclusive
// block exchanges without consuming unrelated incoming requests.
inline constexpr u64 operation_ms = 5000;

inline int run_owner(Transport &wire, auto &volume, auto &files, auto serve) {
    if (volume.mount() != Status::ok || files.attach() != Status::ok ||
        files.collect() != Status::ok || !announce_ready())
        return 1;
    EventLoop loop;
    for (;;) {
        // Drain a published prefix before any exclusive block exchange.
        // Direct replies leave no pending submission or rejected-reply event.
        Event events[abi::depth];
        if (loop.wait(events[0]) != Status::ok)
            return 1;
        usize count = 1;
        while (count < abi::depth && loop.try_pop(events[count]))
            ++count;
        // Coalesce last-drop notifications before new opens consume
        // quota or a removal decides whether to retain an inode.
        bool expired = false;
        for (usize i = 0; i < count; ++i)
            expired |= events[i].kind == xc::Kind::lease_expired;
        if (expired) {
            wire.until = Deadline::after(operation_ms);
            if (files.collect() != Status::ok)
                return 1;
        }
        // Limit admission across a prefix. Each admitted operation still
        // gets its own transport deadline. A late dequeue cannot turn a
        // healthy read into a partial disk transaction with no time left.
        const auto admission = Deadline::after(operation_ms);
        for (usize i = 0; i < count; ++i) {
            const auto &e = events[i];
            if (stopping(e)) {
                wire.until = Deadline::after(operation_ms);
                if (files.collect() != Status::ok)
                    return 1;
                return volume.read_only() || files.sync() == Status::ok ? 0 : 1;
            }
            if (e.kind == xc::Kind::lease_expired)
                continue;
            if (e.kind != xc::Kind::request)
                return 1;
            UniqueHandle attached(e.memory);
            if (FaultOp(e.message.op) == FaultOp::crash && e.badge == u32(Badge::control))
                __builtin_trap();
            Result<Message> result = std::unexpected(Status::timeout);
            if (admission.remaining_ns()) {
                wire.until = Deadline::after(operation_ms);
                if (const auto now = civil::now())
                    volume.set_time(*now / calendar::nanoseconds);
                result = serve(files, e);
            }
            const auto rc =
                result ? reply(e.token(), Status::ok, *result) : reply(e.token(), result.error());
            if ((rc != Status::ok && rc != Status::denied) || volume.status() != Status::ok)
                return 1;
        }
    }
}

inline int with_disk(auto run) {
    auto memory = Mapping::map(service(Slot::volume_state), true);
    if (!memory)
        return 1;
    const auto until = Deadline::after(operation_ms);
    auto client = block::Client::open(service(Slot::block), until);
    if (!client)
        return 1;
    fs::Transport wire{*client, until};
    fs::SectorIO io{&wire, client->capacity(), !client->writable() || !client->can_flush()};
    return run(wire, io, Backing{memory->data(), memory->size()});
}
} // namespace services::fs
