#include "device.hpp"
#include "ipc/route.hpp"
#include "task/process.hpp"
#include "vm/metadata.hpp"

namespace kernel {
using namespace xc::abi;

namespace {
using Devices = vm::SharedMetadataPool<Device>;

// Hardware reservations survive close of the original handle. Only the
// final reference can release the resource. The port bitmap lock never
// covers I/O, allocation, a process wait or a VM revocation.
constinit BlockingLock port_map{contention::Group::device};
u64 ports[65536 / 64];

struct Lease {
    ProcessGate *gate{};
    u64 pid{};
    Handle handle{};

    bool operator==(const Lease &) const = default;
};

// The I/O APIC has one shared register selector. Serialize each routing
// decision and its hardware write. Never carry a process or device pointer
// across the gap between sampling a lease and acquiring the owner.
constinit BlockingLock controller{contention::Group::device};

struct Line {
    bool reserved{}, latched{};
    Lease lease;
};

Line lines[arch::irq_count];

template <class F> bool visit_ports(const Resource &range, F fn) {
    const auto end = range.first + range.count;
    for (u32 i = range.first; i < end;) {
        const auto n = min(end - i, 64 - i % 64);
        const auto mask = (~u64{} >> (64 - n)) << (i % 64);
        if (!fn(ports[i / 64], mask))
            return false;
        i += n;
    }
    return true;
}

bool reserve(const Resource &range) {
    if (range.kind == Object::interrupt) {
        // ISA aliases share one physical pin, including pins above 63.
        BlockingGuard guard(controller);
        const auto pin = arch::irq_pin(range.first);
        for (unsigned line = 0; line < arch::irq_count; ++line)
            if (lines[line].reserved && arch::irq_pin(line) == pin)
                return false;
        lines[range.first].reserved = true;
        return true;
    }
    BlockingGuard guard(port_map);
    if (!visit_ports(range, [](u64 word, u64 mask) { return !(word & mask); }))
        return false;
    return visit_ports(range, [](u64 &word, u64 mask) {
        word |= mask;
        return true;
    });
}

void relinquish(const Resource &range) {
    if (range.kind == Object::interrupt) {
        BlockingGuard guard(controller);
        lines[range.first].reserved = false;
    } else {
        BlockingGuard guard(port_map);
        visit_ports(range, [](u64 &word, u64 mask) {
            word &= ~mask;
            return true;
        });
    }
}
} // namespace

void initialize_devices(unsigned cpus) {
    Devices::initialize(cpus);
}

Result<Handle> Process::claim(const Resource &range) {
    if (range.kind == Object::interrupt) {
        if (range.count != 1 || range.first >= arch::irq_count)
            return std::unexpected(Status::invalid);
    } else if (range.kind != Object::io_ports || !range.count || range.first >= 65536 ||
               range.count > 65536 - range.first) {
        return std::unexpected(Status::invalid);
    }
    if (!reserve(range))
        return std::unexpected(Status::conflict);
    ScopeExit reservation{[&] { relinquish(range); }};
    auto device = Devices::take();
    if (!device)
        return std::unexpected(Status::no_memory);
    device->range = range;
    auto handle = grant(*device);
    if (!handle)
        return std::unexpected(handle.error());
    (void)device.release();
    reservation.release();
    return handle;
}

Status Process::use_device(Handle handle, Object kind, TaskGuard &state) {
    auto *cap = lookup(handle, kind);
    if (!cap || !has(cap->rights, Rights::use))
        return Status::denied;
    auto &device = *cap->device;
    if (kind == Object::io_ports) {
        if (devices.io_lease) {
            if (devices.io_lease == handle)
                return Status::ok;
            return __atomic_load_n(&device.io_in_use, __ATOMIC_RELAXED) ? Status::busy
                                                                        : Status::conflict;
        }
        if (__atomic_test_and_set(&device.io_in_use, __ATOMIC_ACQUIRE))
            return Status::busy;
        devices.io = {device.range.first, device.range.count};
        devices.io_lease = handle;
        // The lease is exclusive before we let another caller in. The
        // VM guard still prevents re-entry with the old I/O bitmap.
        state.reset();
        space.residents().revoke();
        return Status::ok;
    }
    const auto line = device.range.first;
    const Lease owner{gate, id, handle};
    BlockingGuard guard(controller);
    auto &lease = lines[line].lease;
    if (lease.gate && lease != owner)
        return Status::busy;
    lease = owner;
    // An edge queued while the driver was handling the previous event
    // keeps the line masked until the next delivery.
    if (!lines[line].latched && !(devices.interrupts & (1u << line)))
        arch::route_interrupt(line, true);
    return Status::ok;
}

void release_device(Device &device, Process &p, Handle handle) {
    if (device.range.kind == Object::interrupt) {
        const auto line = device.range.first;
        BlockingGuard guard(controller);
        auto &lease = lines[line].lease;
        if (lease == Lease{p.gate, p.id, handle}) {
            arch::route_interrupt(line, false);
            lines[line].latched = false;
            p.devices.interrupts &= ~(1u << line);
            lease = {};
        }
    } else if (p.devices.io_lease == handle) {
        if (p.space.residents().readers())
            panic("resident CPU at I/O lease release");
        p.devices.io = {};
        p.devices.io_lease = {};
        __atomic_clear(&device.io_in_use, __ATOMIC_RELEASE);
    }
    if (device.release()) {
        relinquish(device.range);
        Devices::put(&device);
    }
}

namespace {
void deliver(unsigned line, Lease pending, TaskGuard &state) {
    {
        BlockingGuard guard(controller);
        auto &pin = lines[line];
        if (!pin.latched || pin.lease != pending)
            return;
        pin.latched = false;
    }
    auto *owner = pending.gate->object;
    if (!owner || owner->id != pending.pid || owner->life != Life::running)
        return;
    owner->devices.interrupts |= 1u << line;
    pump(*owner, state);
}
} // namespace

bool interrupt(unsigned line) {
    Lease pending;
    {
        BlockingGuard guard(controller);
        auto &pin = lines[line];
        pending = pin.lease;
        if (pending.gate && !pin.latched) {
            arch::route_interrupt(line, false);
            pin.latched = true;
        }
    }
    arch::end_interrupt();
    if (!pending.gate)
        return true;
    TaskGuard state;
    if (!state.try_acquire(Owner{*pending.gate}))
        return false;
    deliver(line, pending, state);
    return true;
}

void retry_interrupt(unsigned line) {
    Lease pending;
    {
        BlockingGuard guard(controller);
        if (!lines[line].latched)
            return;
        pending = lines[line].lease;
    }
    // A ticket here prevents a stream of short readers from indefinitely
    // delaying delivery. Revalidate after waiting for the owner.
    TaskGuard state{Owner{*pending.gate}};
    deliver(line, pending, state);
}

bool take_interrupt(Process &p, Event &event) {
    if (!p.devices.interrupts)
        return false;
    const auto line = __builtin_ctz(p.devices.interrupts);
    p.devices.interrupts &= p.devices.interrupts - 1;
    event = {};
    event.kind = Kind::interrupt;
    // Only this process can release the lease and clear the pending bit.
    event.correlation = lines[line].lease.handle.value;
    event.message.args[0] = line;
    return true;
}
} // namespace kernel
