#include "device.hpp"
#include "ipc/route.hpp"
#include "task/process.hpp"
#include "vm/metadata.hpp"

namespace kernel {
using namespace xc::abi;

namespace {
// The ordered writer owns both reservations and device references.
// Every live capability pins its device and the containing slab.
using Devices = vm::MetadataPool<Device>;
constinit Devices::LocalPool objects;
Device *lines[arch::irq_count];
u64 ports[65536 / 64];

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
        // ISA aliases share one physical pin. The ordered writer
        // serializes this check with publication after a successful grant.
        // Only the fixed ISA line domain is involved, even for high pins.
        const auto pin = arch::irq_pin(range.first);
        for (unsigned line = 0; line < arch::irq_count; ++line)
            if (lines[line] && arch::irq_pin(line) == pin)
                return false;
        return true;
    }
    if (!visit_ports(range, [](u64 word, u64 mask) { return !(word & mask); }))
        return false;
    return visit_ports(range, [](u64 &word, u64 mask) {
        word |= mask;
        return true;
    });
}

void relinquish(const Resource &range) {
    if (range.kind == Object::interrupt) {
        lines[range.first] = nullptr;
    } else {
        visit_ports(range, [](u64 &word, u64 mask) {
            word &= ~mask;
            return true;
        });
    }
}
} // namespace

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
    auto device = objects.take();
    if (!device)
        return std::unexpected(Status::no_memory);
    device->range = range;
    auto handle = grant(*device);
    if (!handle)
        return std::unexpected(handle.error());
    if (range.kind == Object::interrupt)
        lines[range.first] = device.get();
    (void)device.release();
    reservation.release();
    return handle;
}

Status Process::use_device(Handle handle, Object kind, TaskGuard &state) {
    auto *cap = lookup(handle, kind);
    if (!cap || !has(cap->rights, Rights::use))
        return Status::denied;
    auto &device = *cap->device;
    if (device.owner && (device.owner != this || device.lease != handle))
        return Status::busy;
    bool reload = false;
    if (kind == Object::io_ports) {
        if (devices.io.count && device.owner != this)
            return Status::conflict;
        if (!devices.io.count) {
            devices.io = {device.range.first, device.range.count};
            reload = true;
        }
    } else {
        // A second edge may already be queued while the driver handles
        // the first one. Keep that line masked until the queued delivery.
        if (!(devices.interrupts & (1u << device.range.first)))
            arch::route_interrupt(device.range.first, true);
    }
    device.owner = this;
    device.lease = handle;
    if (reload) {
        // The lease is exclusive before we let another caller in. The
        // VM guard still prevents re-entry with the old I/O bitmap.
        state.reset();
        space.residents().revoke();
    }
    return Status::ok;
}

void release_device(Device &device, Process &p, Handle handle) {
    if (device.owner == &p && device.lease == handle) {
        if (device.range.kind == Object::io_ports) {
            if (p.space.residents().readers())
                panic("resident CPU at I/O lease release");
            p.devices.io = {};
        } else {
            const auto line = device.range.first;
            arch::route_interrupt(line, false);
            p.devices.interrupts &= ~(1u << line);
        }
        device.owner = nullptr;
        device.lease = {};
    }
    if (!--device.refs) {
        relinquish(device.range);
        Devices::put(&device);
    }
}

void interrupt(unsigned line, TaskGuard &state) {
    auto *device = lines[line];
    if (!device || !device->owner)
        return;
    arch::route_interrupt(line, false);
    auto &owner = *device->owner;
    state.cover(Owner{owner});
    owner.devices.interrupts |= 1u << line;
    pump(owner, state);
}

bool take_interrupt(Process &p, Event &event) {
    if (!p.devices.interrupts)
        return false;
    const auto line = __builtin_ctz(p.devices.interrupts);
    p.devices.interrupts &= p.devices.interrupts - 1;
    event = {};
    event.kind = Kind::interrupt;
    event.correlation = lines[line]->lease.value;
    event.message.args[0] = line;
    return true;
}
} // namespace kernel
