#include "device.hpp"
#include "arch/x86_64/pci/bus.hpp"
#include "task/syscall.hpp"
#include "ipc/route.hpp"
#include "task/process.hpp"
#include "vm/metadata.hpp"

namespace kernel {
using namespace xc::abi;

namespace {
using Devices = vm::SharedMetadataPool<Device>;
namespace pci = arch::pci;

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
    bool reserved{}, latched{}, retiring{};
    Lease lease;
    pci::Function *source{};
    BlockingLock lock{contention::Group::device};
};

constinit Line lines[arch::device_vectors];

BlockingLock &route_lock(unsigned line) {
    return line < arch::irq_count ? controller : lines[line].lock;
}

void route(unsigned line, bool active) {
    if (line < arch::irq_count)
        arch::route_interrupt(line, active);
    else
        pci::route(*lines[line].source, active);
}

Result<unsigned> reserve_pci(u32 identity) {
    auto function = pci::select(identity);
    if (!function)
        return std::unexpected(function.error());
    BlockingGuard guard(controller);
    // Only physical vectors are bounded here. A device's reservation
    // outlives its owners and disappears with its final handle.
    unsigned slot = arch::device_vectors;
    for (unsigned i = arch::irq_count; i < arch::device_vectors; ++i) {
        if (lines[i].source == *function)
            return std::unexpected(Status::conflict);
        if (!lines[i].source && slot == arch::device_vectors)
            slot = i;
    }
    if (slot == arch::device_vectors)
        return std::unexpected(Status::limit);
    lines[slot].source = *function;
    return slot;
}

template <class F> bool visit_ports(const Resource &range, F fn) {
    const auto end = range.first + range.count;
    for (u32 i = range.first; i < end;) {
        const auto n = min(end - i, 64 - i % 64);
        const auto mask = low_bits(n) << (i % 64);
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

void relinquish(const Resource &range, unsigned line) {
    if (range.kind == Object::pci) {
        BlockingGuard guard(controller);
        lines[line].source = nullptr;
    } else if (range.kind == Object::interrupt) {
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
    unsigned line = 0;
    if (range.kind == Object::pci) {
        if (range.count != 1)
            return std::unexpected(Status::invalid);
        const auto slot = reserve_pci(range.first);
        if (!slot)
            return std::unexpected(slot.error());
        line = *slot;
    } else {
        if (range.kind == Object::interrupt) {
            if (range.count != 1 || range.first >= arch::irq_count)
                return std::unexpected(Status::invalid);
            line = range.first;
        } else if (range.kind != Object::io_ports || !range.count || range.first >= 65536 ||
                   range.count > 65536 - range.first) {
            return std::unexpected(Status::invalid);
        } else if (range.first < 0xd00 && range.first + range.count > 0xcf8) {
            // Configuration mechanism #1 can reprogram all PCI functions.
            return std::unexpected(Status::denied);
        }
        if (!reserve(range))
            return std::unexpected(Status::conflict);
    }
    ScopeExit reservation{[&] { relinquish(range, line); }};
    auto device = Devices::take();
    if (!device)
        return std::unexpected(Status::no_memory);
    device->range = range;
    device->line = line;
    auto handle = grant(*device);
    if (!handle)
        return std::unexpected(handle.error());
    (void)device.release();
    reservation.release();
    return handle;
}

Status Process::use_device(Handle handle, Object kind, TaskGuard &state) {
    auto *cap = lookup(handle);
    if (!cap || !has(cap->rights, Rights::use) ||
        (cap->kind != kind && !(kind == Object::interrupt && cap->kind == Object::pci)))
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
    const auto line = device.line;
    const Lease owner{gate, id, handle};
    BlockingGuard guard(route_lock(line));
    auto &lease = lines[line].lease;
    if (cap->kind == Object::pci && lease != owner)
        return Status::denied;
    if (lease.gate && lease != owner)
        return Status::busy;
    lease = owner;
    // An edge queued while the driver was handling the previous event
    // keeps the line masked until the next delivery.
    if (!lines[line].latched && !(devices.interrupts & (u64{1} << line)))
        route(line, true);
    return Status::ok;
}

// The caller owns the process gate. The line guard publishes the exclusive
// lease. Once validated, this process alone can drop it. Register I/O and
// domain construction can therefore proceed without the interrupt lock.
i64 control_pci(Process &p, arch::Frame &frame) {
    const auto operation = Call(frame.rax);
    const Handle handle{frame.rdi};
    const auto *cap = p.lookup(handle, Object::pci);
    if (!cap || !has(cap->rights, Rights::use))
        return result(Status::denied);
    const auto line = cap->device->line;
    auto &pin = lines[line];
    BlockingGuard guard(pin.lock);
    const Lease caller{p.gate, p.id, handle};
    if (operation == Call::pci_enable) {
        frame.rsi = 0;
        if (pin.lease == caller)
            return line;
        if (pin.retiring || pin.lease.gate)
            return result(Status::busy);
        const auto status = pci::enable(*pin.source, line, frame.rsi);
        if (status != Status::ok)
            return result(status);
        pin.lease = caller;
        return line;
    }
    if (pin.lease != caller)
        return result(Status::denied);
    auto &source = *pin.source;
    guard.reset();
    if (operation == Call::pci_config)
        return encode(pci::config(source, frame.rsi, frame.rdx));
    if (operation == Call::pci_map_dma) {
        const auto *memory = p.lookup(Handle{frame.rsi}, Object::region);
        if (!memory || !has(memory->rights, Rights::read | Rights::write) ||
            memory->region->exclusive)
            return result(Status::denied);
        return encode(pci::map(source, line, *memory->region));
    }
    if (operation != Call::pci_read && operation != Call::pci_write)
        return result(Status::invalid);
    auto value = pci::access(source, frame.rsi, frame.rdx, frame.r10, operation == Call::pci_write,
                             frame.r8);
    if (!value)
        return result(value.error());
    frame.rsi = *value;
    return 0;
}

void release_device(Device &device, Process &p, Handle handle) {
    if (device.range.kind == Object::interrupt || device.range.kind == Object::pci) {
        const auto line = device.line;
        BlockingGuard guard(route_lock(line));
        auto &lease = lines[line].lease;
        if (lease == Lease{p.gate, p.id, handle}) {
            route(line, false);
            lines[line].latched = false;
            p.devices.interrupts &= ~(u64{1} << line);
            lease = {};
            if (auto *source = lines[line].source) {
                lines[line].retiring = true;
                guard.unlocked([&] { pci::reset(*source, line); });
                lines[line].retiring = false;
            }
        }
    } else if (p.devices.io_lease == handle) {
        if (p.space.residents().readers())
            panic("resident CPU at I/O lease release");
        p.devices.io = {};
        p.devices.io_lease = {};
        __atomic_clear(&device.io_in_use, __ATOMIC_RELEASE);
    }
    if (device.release()) {
        relinquish(device.range, device.line);
        Devices::put(&device);
    }
}

namespace {
void deliver(unsigned line, Lease pending, TaskGuard &state) {
    {
        BlockingGuard guard(route_lock(line));
        auto &pin = lines[line];
        if (!pin.latched || pin.lease != pending)
            return;
        pin.latched = false;
    }
    auto *owner = pending.gate->object;
    if (!owner || owner->id != pending.pid || owner->life != Life::running)
        return;
    owner->devices.interrupts |= u64{1} << line;
    pump(*owner, state);
}
} // namespace

bool interrupt(unsigned line) {
    Lease pending;
    {
        BlockingGuard guard(route_lock(line));
        auto &pin = lines[line];
        pending = pin.lease;
        if (pending.gate && !pin.latched) {
            route(line, false);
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
        BlockingGuard guard(route_lock(line));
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
    const auto line = __builtin_ctzg(p.devices.interrupts);
    p.devices.interrupts &= p.devices.interrupts - 1;
    event = {};
    event.kind = Kind::interrupt;
    // Only this process can release the lease and clear the pending bit.
    event.correlation = lines[line].lease.handle.value;
    event.message.args[0] = line;
    return true;
}
} // namespace kernel
