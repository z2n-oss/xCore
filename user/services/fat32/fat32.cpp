#include "request.hpp"
#include "client/block.hpp"
#include "client/civil_time.hpp"
#include "client/lifecycle.hpp"
#include "protocol/fault.hpp"
#include "services/files/transfer.hpp"
#include <xc/calendar.hpp>

namespace services::fat32 {
namespace {
constexpr u64 operation_ms = 5000;

struct Transport {
    block::Client &device;
    Deadline until;
};

Result<Message> serve(FileSystem &files, const Event &event) {
    const auto &call = event.message;
    const auto op = FileOp(call.op);
    if (fs::by_handle(op)) {
        auto key = lease_key(event.token(), Handle{call.args[0]});
        if (!key)
            return std::unexpected(key.error());
        return fs::transfer_request(files, *key, event);
    }
    if (!event.memory)
        return handle(files, event);
    if (!packed_paths(call))
        return std::unexpected(Status::invalid);
    const auto access = op == FileOp::list ? Access::read_write : Access::read;
    auto names = Mapping::create({.length = align_up(call.args[2] + call.args[3]),
                                  .memory = event.memory,
                                  .access = access});
    if (!names)
        return std::unexpected(names.error());
    return handle(files, event, {names->data<char>(), names->size()});
}

int run() {
    auto memory = Mapping::map(service(Slot::volume_state), true);
    if (!memory)
        return 1;
    const auto until = Deadline::after(operation_ms);
    auto client = block::Client::open(service(Slot::block), until);
    if (!client)
        return 1;
    Transport wire{*client, until};
    SectorIO io{&wire, client->capacity(), !client->writable() || !client->can_flush()};
    Volume volume(io);
    Catalog catalog({memory->data(), memory->size()});
    FileSystem files(volume, catalog);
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
        // Bound a whole admitted prefix. The supervisor can then budget
        // one pending batch and one final checkpoint, regardless of depth.
        wire.until = Deadline::after(operation_ms);
        for (usize i = 0; i < count; ++i) {
            const auto &e = events[i];
            if (stopping(e)) {
                wire.until = Deadline::after(operation_ms);
                if (files.collect() != Status::ok)
                    return 1;
                return volume.read_only() || files.sync() == Status::ok ? 0 : 1;
            }
            if (e.kind == xc::Kind::lease_expired) {
                if (files.collect() != Status::ok)
                    return 1;
                continue;
            }
            if (e.kind != xc::Kind::request)
                return 1;
            UniqueHandle attached(e.memory);
            if (FaultOp(e.message.op) == FaultOp::crash && e.badge == u32(Badge::control))
                __builtin_trap();
            if (const auto now = civil::now())
                volume.set_time(*now / calendar::nanoseconds);
            auto result = wire.until.remaining_ns()
                              ? serve(files, e)
                              : Result<Message>{std::unexpected(Status::timeout)};
            const auto rc =
                result ? reply(e.token(), Status::ok, *result) : reply(e.token(), result.error());
            if ((rc != Status::ok && rc != Status::denied) || volume.status() != Status::ok)
                return 1;
        }
    }
}
} // namespace

Status Leases::bind(abi::ReplyToken token, Handle handle, u64 key) {
    auto bound = lease_key(token, handle, key);
    return bound ? Status::ok : bound.error();
}

Result<bool> Leases::live(u64 key) {
    return leased(key);
}

Status SectorIO::read(u64 lba, void *buffer, usize count) {
    auto &wire = *static_cast<Transport *>(context);
    return wire.device.read(lba, static_cast<u8 *>(buffer), count, wire.until);
}

Status SectorIO::write(u64 lba, const void *buffer, usize count) {
    auto &wire = *static_cast<Transport *>(context);
    return wire.device.write(lba, static_cast<const u8 *>(buffer), count, wire.until);
}

Status SectorIO::flush() {
    auto &wire = *static_cast<Transport *>(context);
    return wire.device.flush(wire.until);
}
} // namespace services::fat32

int app_main(const xc::abi::Startup &) {
    return services::fat32::run();
}
