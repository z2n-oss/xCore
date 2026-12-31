#include "diag/trace.hpp"
#include "handles.hpp"
#include "transfer.hpp"
#include "device/device.hpp"
#include "ipc/port.hpp"
#include "ipc/route.hpp"
#include "task/process.hpp"

namespace kernel {
using namespace xc::abi;

namespace {
// Anonymous listeners have an independent quota. A live send handle
// pins the slot even if the creating server has already gone away.
struct PortPool {
    Port ports[max_processes];
    Slots<max_processes> available;
};

constinit PortPool managed{}, local{};

// The CPU that releases a handle can differ from the installing CPU.
// Unsigned deltas wrap individually. Their sum is exact under exclusive
// scheduling ownership, when no local mutation is in progress.
struct alignas(64) HandleDelta {
    u64 live;
};

constinit HandleDelta deltas[arch::max_cpus]{};

// Queue before admission. A stalled table user cannot hold up a control
// operation on another CPU. Refusal leaves the table unchanged.
class [[nodiscard]] LocalTable {
    Guard table_;
    TaskLock::Domain::Participant admitted_;

  public:
    LocalTable(Process &owner, TicketLock &lock)
        : table_(lock), admitted_(scheduler_lock.domain, arch::cpu(), Owners{owner}) {
        if (!admitted_)
            contention::admission_busy();
    }

    explicit operator bool() const { return bool(admitted_); }
};

Handle issue(HandleTable &table, unsigned b, Capability next) {
    auto &bank = table.banks[b];
    const auto offset = bank.take();
    if (offset == HandleTable::width)
        return {};
    trace::record(trace::Op::handle, 0, offset, HandleTable::width);
    auto &cap = bank.entries[offset];
    const auto generation = cap.generation + 1;
    next.generation = (next.generation & Capability::reserved) | generation;
    cap = next;
    const auto i = b * HandleTable::width + offset;
    return Handle{(generation << 8) | (i + 1)};
}

Handle install_locked(HandleTable &table, unsigned b, Capability next) {
    auto handle = issue(table, b, next);
    if (handle)
        ++deltas[arch::cpu()].live;
    return handle;
}

// Exclusive ownership stabilizes every vacancy map. Take only the
// selected bank to exclude readers that pin without joining admission.
Handle install_ordered(HandleTable &table, unsigned first, Capability next) {
    for (unsigned i = 0; i < HandleTable::count; ++i) {
        const auto b = (first + i) % HandleTable::count;
        auto &bank = table.banks[b];
        if (bank.vacant().first() == HandleTable::width)
            continue;
        Guard guard(bank.lock);
        return install_locked(table, b, next);
    }
    trace::record(trace::Op::handle, 0, HandleTable::width, HandleTable::width);
    return {};
}

Handle install(Process &process, Capability next) {
    auto &table = process.handles;
    auto handle = install_ordered(table, table.next, next);
    if (!handle)
        return {};
    table.next = (table.next + 1) % HandleTable::count;
    if (next.kind == Object::port) {
        if (!table.ports.give(HandleTable::index(handle)))
            panic("duplicate port slot");
        ++next.port->refs;
    } else if (next.kind == Object::region)
        next.region->retain();
    else if (next.kind == Object::io_ports || next.kind == Object::interrupt) {
        ++next.device->refs;
        ++process.devices.handles;
    }
    return handle;
}

void vacate(HandleTable &table, unsigned index) {
    auto &cap = table[index];
    cap.kind = Object::none;
    // Exhausted generations never wrap to a previously valid handle.
    if (cap.generation < Capability::last_generation)
        table.banks[index / HandleTable::width].give(index % HandleTable::width);
}

void remove_locked(Process &owner, unsigned index) {
    vacate(owner.handles, index);
    --deltas[arch::cpu()].live;
}
} // namespace

u64 count_handles() {
    u64 total = 0;
    for (const auto &delta : deltas)
        total += delta.live;
    return total;
}

void Process::inherit_handles(const Process &parent) {
    handles.next = parent.handles.next;
    handles.ports = parent.handles.ports;
    for (unsigned b = 0; b < HandleTable::count; ++b)
        handles.banks[b].inherit(parent.handles.banks[b]);
    auto &live = deltas[arch::cpu()].live;
    handles.allocated([&](unsigned i) {
        auto &cap = handles[i];
        if (cap.kind == Object::none)
            return;
        // Snapshot after clone re-entry. Keep the consumed generation,
        // but never retain a reference owned by the parent's mailbox.
        if (cap.generation & Capability::reserved) {
            cap.region = nullptr;
            cap.generation &= ~Capability::reserved;
            vacate(handles, i);
            return;
        }
        if (cap.kind == Object::region) {
            cap.region->retain();
        } else {
            // Only the creator can receive on its anonymous endpoint.
            if (cap.port->anonymous)
                cap.rights = Rights::send;
            ++cap.port->refs;
        }
        ++live;
    });
}

void Capability::clear(Process &owner, u32 index, RetiredRegions &retired) {
    if (kind == Object::none)
        return;
    const auto previous = kind;
    {
        // Exclusive scheduling ownership prevents slot reuse until
        // release of any port or device state has completed.
        Guard table(owner.handles.banks[index / HandleTable::width].lock);
        if (kind == Object::port && !owner.handles.ports.erase(index))
            panic("missing port slot");
        generation &= ~reserved;
        remove_locked(owner, index);
    }
    if (previous == Object::region)
        retired.drop(*region);
    if (previous == Object::port && !--port->refs) {
        auto &pool = port->anonymous ? local : managed;
        pool.available.give(port - pool.ports);
    }
    if (previous == Object::io_ports || previous == Object::interrupt) {
        release_device(*device, owner, Handle{(generation << 8) | (index + 1)});
        --owner.devices.handles;
    }
}

Handle Process::grant(Device &device) {
    return install(
        *this,
        {.kind = device.range.kind, .rights = Rights::use | Rights::transfer, .device = &device});
}

Handle Process::authority() {
    Capability system{};
    system.kind = Object::system;
    system.rights = Rights::launch | Rights::manage | Rights::power | Rights::allocate_port |
                    Rights::hardware | Rights::boot_files;
    return install(*this, system);
}

bool Process::authorized(Handle handle, Rights rights) {
    auto *cap = lookup(handle, Object::system);
    return cap && has(cap->rights, rights);
}

Handle Process::grant(Port &port, u32 badge, Rights rights) {
    return install(*this, {.kind = Object::port, .rights = rights, .badge = badge, .port = &port});
}

Handle Process::grant(Region &region, Rights rights) {
    return install(*this, {.kind = Object::region, .rights = rights, .region = &region});
}

Handle Process::reserve_grant(Region &region, Rights rights) {
    return install(*this, Capability::reservation(region, rights));
}

void Process::withdraw_grant(Handle handle, RetiredRegions &retired) {
    handles.reservation(handle).clear(*this, HandleTable::index(handle), retired);
}

Region *Process::export_region(Handle handle, Rights rights) {
    const auto *cap = lookup(handle, Object::region);
    if (!cap || !has(cap->rights, Rights::transfer | rights) || !has(rights, Rights::read))
        return nullptr;
    return cap->region;
}

Result<u32> GrantBatch::transfer(Process &sender, Process &server, const Submission *items,
                                 u32 count) {
    if (count > depth || &sender == &server)
        return std::unexpected(Status::unsupported);
    Guard source[HandleTable::count];
    auto &target = server.handles;

    struct Run {
        Region *region;
        u32 first, end;
    } runs[depth];

    unsigned used = 0, grants = 0;
    for (unsigned i = 0; i < count;) {
        const auto &item = items[i];
        if (!item.memory) {
            ++i;
            continue;
        }
        const auto index = HandleTable::index(item.memory);
        if (index >= max_handles)
            return std::unexpected(Status::denied);
        const auto b = index / HandleTable::width;
        if (!source[b] && !source[b].try_acquire(sender.handles.banks[b].lock))
            return std::unexpected(Status::busy);
        auto *region = sender.export_region(item.memory, item.rights);
        if (!region)
            return std::unexpected(Status::denied);
        const auto first = i++;
        while (i < count && items[i].memory == item.memory && items[i].rights == item.rights)
            ++i;
        runs[used++] = {region, first, i};
        grants += i - first;
    }
    // Reserve from any idle banks, starting near the sending CPU.
    // All claims are nonblocking and protect the plan through publication.
    const auto cpu = arch::cpu();
    u8 plan[depth];
    unsigned planned = 0;
    bool busy = false;
    for (unsigned i = 0; planned < grants && i < HandleTable::count; ++i) {
        const auto b = (cpu + i) % HandleTable::count;
        auto &bank = target.banks[b];
        if (bank.full_hint())
            continue;
        if (!destination_[b].try_acquire(bank.lock)) {
            busy = true;
            continue;
        }
        auto free = bank.vacant();
        while (planned < grants && free.take() != HandleTable::width)
            plan[planned++] = u8(b);
    }
    if (planned < grants)
        return std::unexpected(busy ? Status::busy : Status::limit);

    // No remaining operation can reject a submission. The caller has
    // already checked the receiver, mailbox, sequence and reply credits.
    unsigned next = 0;
    deltas[cpu].live += planned;
    for (unsigned r = 0; r < used; ++r) {
        const auto [region, first, end] = runs[r];
        region->retain(end - first);
        for (auto i = first; i < end; ++i) {
            grants_[i] =
                issue(target, plan[next++], Capability::reservation(*region, items[i].rights));
            if (!grants_[i])
                panic("missing grant slot");
        }
    }
    return grants;
}

Status Process::try_close_memory(Handle handle) {
    vm::RegionRef retired;
    LocalTable table(*this, handles.lock(handle));
    if (!table)
        return Status::busy;
    if (life != Life::running)
        return Status::cancelled;
    auto *cap = lookup(handle);
    if (!cap)
        return Status::denied;
    if (cap->kind != Object::region)
        return Status::unsupported;
    retired = vm::RegionRef::adopt(cap->region);
    remove_locked(*this, HandleTable::index(handle));
    return Status::ok;
}

Status Process::close(Handle handle) {
    RetiredRegions retired;
    TaskGuard state(scheduler_lock, Owners{*this});
    if (life != Life::running)
        return Status::cancelled;
    if (auto *cap = lookup(handle, Object::io_ports);
        cap && cap->device->owner == this && cap->device->lease == handle) {
        // Keep both the lease and the VM guard until every old bitmap
        // is unreachable. Another process cannot acquire these ports
        // during the drain. Resolve the capability again after re-entry.
        state.unlocked([&] { space.residents().revoke(); });
        if (life != Life::running)
            return Status::cancelled;
    }
    return close(handle, retired, state);
}

Status Process::close(Handle handle, RetiredRegions &retired, TaskGuard &state) {
    auto *cap = lookup(handle);
    if (!cap)
        return Status::denied;
    if (cap->kind == Object::port && cap->port->bound() && has(cap->rights, Rights::bind)) {
        if (!cap->port->anonymous)
            return Status::busy;
        disconnect(*this, retired, state);
    }
    cap->clear(*this, HandleTable::index(handle), retired);
    return Status::ok;
}

Status Process::inherit(Process &from, const Grant &source, Handle &out) {
    auto *cap = from.lookup(source.handle);
    if (!cap || !has(cap->rights, Rights::transfer | source.rights))
        return Status::denied;
    switch (cap->kind) {
    case Object::region:
        if (!has(source.rights, Rights::read) || source.badge)
            return Status::denied;
        out = grant(*cap->region, source.rights);
        break;
    case Object::port:
        if (source.rights != Rights::send || !has(cap->rights, Rights::bind))
            return Status::denied;
        out = grant(*cap->port, source.badge, source.rights);
        break;
    case Object::io_ports:
    case Object::interrupt:
        if (source.rights != Rights::use || source.badge)
            return Status::denied;
        out = install(*this, {.kind = cap->kind, .rights = source.rights, .device = cap->device});
        break;
    default:
        return Status::denied;
    }
    return out ? Status::ok : Status::limit;
}

Result<Handle> make_port(Process &process, PortMode mode) {
    const bool bind = mode != PortMode::detached;
    if (bind && process.endpoint.listener)
        return std::unexpected(Status::conflict);
    const bool anonymous = mode == PortMode::anonymous;
    auto &pool = anonymous ? local : managed;
    const auto slot = pool.available.take();
    if (slot == max_processes)
        return std::unexpected(Status::limit);
    ScopeExit undo{[&] { pool.available.give(slot); }};
    auto &port = pool.ports[slot];
    if (port.refs || port.bound() || port.destination())
        panic("live port in free pool");
    port.anonymous = anonymous;
    const auto rights = Rights::send | Rights::bind;
    auto handle = process.grant(port, 0, anonymous ? rights : rights | Rights::transfer);
    if (!handle)
        return std::unexpected(Status::limit);
    undo.release();
    if (bind) {
        if (!port.bind(process))
            panic("duplicate port binding");
        process.endpoint.listener = &port;
        port.publish(true);
    }
    return handle;
}

Result<Handle> Process::memory(usize pages) {
    if (!pages || pages >= vm::user_end / page_size)
        return std::unexpected(Status::invalid);
    if (!space.can_allocate())
        return std::unexpected(Status::no_memory);
    auto object = Region::create(pages * page_size);
    if (!object)
        return std::unexpected(Status::no_memory);
    // Allocate before admission. A failed publication drops the private
    // reference only after the table guard and admission have gone away.
    const Capability next{
        .kind = Object::region, .rights = Rights::memory_all, .region = object.get()};
    const auto first = arch::cpu() % HandleTable::count;
    for (unsigned i = 0; i < HandleTable::count; ++i) {
        const auto b = (first + i) % HandleTable::count;
        auto &bank = handles.banks[b];
        if (bank.full_hint())
            continue;
        LocalTable table(*this, bank.lock);
        if (!table)
            break;
        if (life != Life::running)
            return std::unexpected(Status::cancelled);
        if (auto handle = install_locked(handles, b, next)) {
            (void)object.release();
            return handle;
        }
    }
    // Recheck apparent exhaustion at a single point in time. A remote
    // close could have freed a previously visited bank during the scan.
    TaskGuard state(scheduler_lock, Owners{*this});
    if (life != Life::running)
        return std::unexpected(Status::cancelled);
    auto handle = install_ordered(handles, first, next);
    if (!handle)
        return std::unexpected(Status::limit);
    (void)object.release();
    return handle;
}

Result<u64> Process::map(const MapRequest &request) {
    if (!request.memory)
        return space.map(request, {}, Access::all);
    Guard table(handles.lock(request.memory));
    auto *cap = lookup(request.memory, Object::region);
    if (!cap || !has(cap->rights, Rights::read))
        return std::unexpected(Status::denied);
    const auto maximum = has(cap->rights, Rights::write) ? Access::read_write : Access::read;
    vm::RegionRef object{cap->region};
    table.reset();
    return space.map(request, static_cast<vm::RegionRef &&>(object), maximum);
}
} // namespace kernel
