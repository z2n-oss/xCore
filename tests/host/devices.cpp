#include "device/device.hpp"
#include "fixture_process.hpp"
#include "vm/metadata.hpp"
#include <atomic>

namespace kernel {
using namespace xc::abi;

namespace {
u32 routed;

void check(bool value, const char *why) {
    if (!value)
        panic(why);
}

Handle issued(Result<Handle> handle) {
    check(handle.has_value(), "device fixture allocation failed");
    return *handle;
}

void drop(Process &owner, Handle handle, TaskGuard &state) {
    RetiredRegions retired;
    check(owner.close(handle, retired, state) == Status::ok && !retired && !owner.lookup(handle),
          "device close did not retire its handle");
}

void growth(const std::atomic<unsigned> &pages) {
    constexpr unsigned stride = vm::MetadataPool<Device>::capacity;
    constexpr unsigned total = stride * 3 + 1;
    static_assert(total > 64 && total * 2 <= 65536);
    FixtureProcess owner{};
    owner.life = Life::running;
    TaskGuard state(scheduler_lock, Owner{owner});
    check(owner.handles.prepare() == Status::ok, "device owner startup");
    Handle handles[total];
    Device *anchors[4];
    for (unsigned i = 0; i < total; ++i) {
        handles[i] = issued(owner.claim({Object::io_ports, i * 2, 1}));
        if (!(i % stride))
            anchors[i / stride] = owner.lookup(handles[i])->device;
    }
    check(owner.devices.handles == total, "incorrect device count after growth");
    // Port 63 is free, port 64 is occupied. A failing overlap across
    // words must leave every prefix bit free.
    check(owner.claim({Object::io_ports, 63, 2}) == std::unexpected(Status::conflict),
          "overlapping I/O range accepted");
    drop(owner, issued(owner.claim({Object::io_ports, 63, 1})), state);

    const auto peak = pages.load();
    for (unsigned i = 0; i < total; ++i)
        if (i % stride)
            drop(owner, handles[i], state);
    check(pages.load() == peak && owner.devices.handles == 4, "released a pinned slab");
    unsigned left = 4;
    for (unsigned n : {1u, 3u, 0u, 2u}) {
        const auto index = n * stride;
        auto *device = owner.lookup(handles[index])->device;
        check(device == anchors[n] && device->refs == 1 && device->range.first == index * 2,
              "moved or corrupted a live device");
        drop(owner, handles[index], state);
        --left;
        check(pages.load() == peak - (4 - left) && owner.devices.handles == left,
              "sparse device reclamation");
    }
    check(owner.devices.idle(), "stale device state");
}

void rollback(unsigned &budget, const std::atomic<unsigned> &pages) {
    constexpr Resource ports{Object::io_ports, 65406, 130};
    constexpr Resource line{Object::interrupt, 4, 1};
    {
        FixtureProcess owner{};
        owner.life = Life::running;
        TaskGuard state(scheduler_lock, Owner{owner});
        check(owner.handles.prepare({.slots = 1}) == Status::ok, "limited owner startup");
        const auto before = pages.load();
        const auto blocker = issued(owner.authority());
        for (auto range : {ports, line}) {
            check(owner.claim(range) == std::unexpected(Status::limit) && owner.devices.idle() &&
                      pages.load() == before,
                  "handle policy refusal leaked a device");
        }
        drop(owner, blocker, state);
        for (auto range : {ports, line}) {
            budget = 0;
            check(owner.claim(range) == std::unexpected(Status::no_memory) &&
                      owner.devices.idle() && pages.load() == before,
                  "device frame failure");
            budget = ~0u;
            drop(owner, issued(owner.claim(range)), state);
        }
        check(owner.claim({Object::io_ports, ports.first, ports.count + 1}) ==
                      std::unexpected(Status::invalid) &&
                  owner.claim({Object::io_ports, 0, 0}) == std::unexpected(Status::invalid) &&
                  owner.claim({Object::interrupt, arch::irq_count, 1}) ==
                      std::unexpected(Status::invalid),
              "invalid resource range");
    }
    FixtureProcess owner{};
    owner.life = Life::running;
    TaskGuard state(scheduler_lock, Owner{owner});
    check(owner.handles.prepare() == Status::ok, "table owner startup");
    Handle blockers[HandleTable::per_segment];
    for (auto &handle : blockers)
        handle = issued(owner.authority());
    const auto before = pages.load();
    // The first page is a device slab. Fail each subsequent metadata
    // acquisition needed to install the grant in a new segment.
    for (auto available : {1u, 2u}) {
        budget = available;
        check(owner.claim(line) == std::unexpected(Status::no_memory) && !budget &&
                  owner.devices.idle() && pages.load() == before,
              "device survived failed handle growth");
        interrupt(line.first, state);
    }
    budget = ~0u;
    drop(owner, issued(owner.claim(line)), state);
    for (auto handle : blockers)
        drop(owner, handle, state);
}

void leases() {
    FixtureProcess owner{}, peer{};
    owner.life = peer.life = Life::running;
    TaskGuard state(scheduler_lock, Owner{owner});
    state.cover(Owner{peer});
    check(owner.handles.prepare() == Status::ok && peer.handles.prepare() == Status::ok,
          "lease owner startup");
    constexpr Resource line{Object::interrupt, 0, 1}, alias{Object::interrupt, 2, 1};
    const auto source = issued(owner.claim(line));
    Handle lease;
    check(peer.inherit(owner, {source, Rights::use, 0}, lease) == Status::ok &&
              peer.use_device(lease, Object::interrupt, state) == Status::ok && routed == 1 &&
              owner.use_device(source, Object::interrupt, state) == Status::busy,
          "exclusive device lease");
    drop(owner, source, state);
    check(owner.claim(alias) == std::unexpected(Status::conflict),
          "duplicate reservation through a pin alias");
    // Pins 95 and 31 are distinct even though they share their low five bits.
    drop(owner, issued(owner.claim({Object::interrupt, 1, 1})), state);

    interrupt(line.first, state);
    Event event{};
    check(!routed && take_interrupt(peer, event) && event.kind == Kind::interrupt &&
              event.correlation == lease.value && event.message.args[0] == line.first,
          "IRQ payload lost its lease");
    check(peer.use_device(lease, Object::interrupt, state) == Status::ok && routed == 1,
          "IRQ rearm");
    interrupt(line.first, state);
    drop(peer, lease, state);
    interrupt(line.first, state);
    check(!take_interrupt(peer, event) && peer.devices.idle() && !routed,
          "IRQ survived the last handle");
    drop(owner, issued(owner.claim(alias)), state);
}
} // namespace

u32 arch::irq_pin(unsigned line) {
    if (!line || line == 2)
        return 95;
    if (line == 1)
        return 31;
    return line == 4 ? 119 : line;
}

void arch::route_interrupt(unsigned line, bool enable) {
    check(line < irq_count, "invalid routed line");
    if (enable)
        routed |= 1u << line;
    else
        routed &= ~(1u << line);
}

void check_devices(unsigned &budget, const std::atomic<unsigned> &pages) {
    const auto before = pages.load();
    const auto handles = count_handles();
    growth(pages);
    rollback(budget, pages);
    leases();
    check(pages.load() == before && count_handles() == handles, "device test leaked ownership");
}
} // namespace kernel
