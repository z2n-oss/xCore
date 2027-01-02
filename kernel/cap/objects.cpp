#include "handles.hpp"
#include "diag/counter.hpp"
#include "arch/per_cpu.hpp"
#include "transfer.hpp"
#include "device/device.hpp"
#include "ipc/port.hpp"
#include "ipc/route.hpp"
#include "task/process.hpp"

namespace kernel {
using namespace xc::abi;

namespace {
constexpr auto delegable =
    Rights::launch | Rights::manage | Rights::reserve | Rights::launch_for | Rights::launch_issuer;

constexpr bool can_share(Rights source, Rights requested) {
    return has(requested, Rights::read) && has(source, Rights::transfer | requested);
}

// A live send handle keeps its listener stable after unbinding.
using Ports = vm::SharedMetadataPool<Port>;

// The CPU that releases a handle can differ from the installing CPU.
struct alignas(64) HandleDelta {
    LocalBalance live;
};

constinit arch::PerCpu<HandleDelta> deltas;

// Queue before admission. A stalled table user cannot hold up a control
// operation on another CPU. Refusal leaves the table unchanged.
class [[nodiscard]] LocalTable {
    Guard table_;
    LocalReaders::Pin admitted_;

  public:
    LocalTable(ProcessGate &gate, unsigned cpu, TicketLock &lock)
        : table_(lock), admitted_(gate.enter(cpu)) {}

    explicit operator bool() const { return bool(admitted_); }
};

Result<Handle> install(Process &process, Capability next) {
    auto &table = process.handles;
    auto handle = table.install(table.next, next);
    if (!handle)
        return std::unexpected(handle.error());
    deltas[arch::cpu()].live.credit();
    table.next = (table.next + 1) % HandleTable::count;
    if (next.kind == Object::port || next.kind == Object::lease_slot)
        next.port->retain();
    else if (next.kind == Object::region)
        next.region->retain();
    else if (is_device(next.kind)) {
        next.device->retain();
        ++process.devices.handles;
    }
    return handle;
}

Result<Handle> install_system(Process &owner, Rights rights) {
    Capability cap{};
    cap.kind = Object::system;
    cap.revision = 0;
    cap.rights = rights;
    return install(owner, cap);
}

void drop(Process &owner, u32 index, const Capability &cap, RetiredRegions &retired,
          LeaseReleases &leases) {
    if (cap.kind == Object::region)
        retired.drop(*cap.region);
    else if (cap.kind == Object::port || cap.kind == Object::lease_slot)
        cap.port->drop();
    else if (cap.kind == Object::lease)
        leases.drop(*cap.lease);
    else if (is_device(cap.kind)) {
        release_device(*cap.device, owner, HandleTable::encode(index, cap.generation));
        --owner.devices.handles;
    }
}

void remove_locked(Process &owner, unsigned index, Capability &cap, unsigned cpu) {
    owner.handles.vacate(index, cap);
    deltas[cpu].live.debit();
}
} // namespace

void initialize_handles(unsigned cpus) {
    Ports::initialize(cpus);
    LeaseBook::initialize(cpus);
    initialize_devices(cpus);
    deltas.initialize(cpus);
}

u64 count_handles() {
    return LocalBalance::sample(deltas, &HandleDelta::live);
}

Status Process::inherit_handles(const Process &parent) {
    if (auto status = handles.inherit(parent.handles); status != Status::ok)
        return status;
    u64 acquired = 0;
    handles.allocated([&](unsigned i, Capability &cap) {
        // Snapshot after clone re-entry. Keep the consumed generation,
        // but never retain a reference owned by the parent's mailbox.
        if (cap.generation & Capability::reserved) {
            cap.region = nullptr;
            handles.vacate(i, cap);
            return;
        }
        if (cap.kind == Object::region) {
            cap.region->retain();
        } else if (cap.kind == Object::lease) {
            LeaseBook::retain(*cap.lease);
        } else if (cap.kind == Object::lease_slot) {
            cap.port->retain();
        } else if (cap.kind == Object::port) {
            // Only the creator can receive on its anonymous endpoint.
            if (cap.port->anonymous)
                cap.rights = Rights::send;
            cap.port->retain();
        } else
            panic("unexpected capability during fork");
        ++acquired;
    });
    if (acquired)
        deltas[arch::cpu()].live.credit(acquired);
    return Status::ok;
}

void Port::drop() {
    if (release())
        Ports::put(this);
}

void Capability::clear(Process &owner, u32 index, RetiredRegions &retired, LeaseReleases &leases) {
    if (kind == Object::none)
        return;
    const auto previous = *this;
    {
        // Exclusive process control prevents slot reuse until
        // release of any port or device state has completed.
        Guard table(owner.handles.bank(HandleTable::stripe(index)).lock);
        remove_locked(owner, index, *this, arch::cpu());
    }
    drop(owner, index, previous, retired, leases);
}

void Process::retire_handles(RetiredRegions &retired, LeaseReleases &leases) {
    // A failed draft was never published. A stopped process has lost
    // its last assignment and drained all table readers. No slot in
    // either table will be reused before the backing pages disappear.
    if ((life != Life::constructing && life != Life::stopping) || departures)
        panic("retiring an active handle table");
    u64 released = 0;
    handles.drain([&](u32 index, const Capability &cap) {
        drop(*this, index, cap, retired, leases);
        ++released;
    });
    if (released)
        deltas[arch::cpu()].live.debit(released);
}

Result<Handle> Process::grant(Device &device) {
    return install(
        *this,
        {.kind = device.range.kind, .rights = Rights::use | Rights::transfer, .device = &device});
}

Result<Handle> Process::root_authority() {
    if (!initial())
        return std::unexpected(Status::denied);
    constexpr auto rights = delegable | Rights::issue_subject | Rights::power |
                            Rights::allocate_port | Rights::hardware;
    return install_system(*this, rights);
}

Result<Handle> Process::delegate(Process &from, Handle authority, Rights subset) {
    // Only init can delegate management. An issuer launch transfers no
    // other system rights, including the right to create another issuer.
    const bool issuer = subset == Rights::issue_subject;
    const auto required = issuer && !from.initial() ? Rights::launch_issuer : subset;
    if (authority_kind != Authority::none || subset == Rights::none ||
        (!issuer && (!from.initial() || !has(delegable, subset))) ||
        !from.authorized(authority, required))
        return std::unexpected(Status::denied);
    auto handle = install_system(*this, subset);
    if (handle)
        authority_kind = Authority::delegated;
    return handle;
}

bool Process::authorized(Handle handle, Rights rights) {
    auto *cap = lookup(handle, Object::system);
    return cap && has(cap->rights, rights);
}

Result<Handle> Process::grant(Port &port, u32 badge, Rights rights) {
    return install(*this, {.kind = Object::port, .rights = rights, .badge = badge, .port = &port});
}

Result<Handle> Process::grant(Region &region, Rights rights) {
    return install(*this, {.kind = Object::region, .rights = rights, .region = &region});
}

Result<Handle> Process::reserve_grant(Region &region, Rights rights) {
    return install(*this, Capability::reservation(region, rights));
}

void Process::withdraw_grant(Handle handle, RetiredRegions &retired) {
    LeaseReleases leases;
    handles.reservation(handle).clear(*this, HandleTable::index(handle), retired, leases);
}

Region *Process::export_region(Handle handle, Rights rights) {
    const auto *cap = lookup(handle, Object::region);
    if (!cap || !can_share(cap->rights, rights))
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
        if (!sender.handles.valid(item.memory))
            return std::unexpected(Status::denied);
        const auto b = HandleTable::stripe(HandleTable::index(item.memory));
        if (!source[b] && !source[b].try_acquire(sender.handles.bank(b).lock))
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
        auto &bank = target.bank(b);
        if (bank.full_hint())
            continue;
        if (!destination_[b].try_acquire(bank.lock)) {
            busy = true;
            continue;
        }
        const auto end = planned + bank.available(grants - planned);
        while (planned < end)
            plan[planned++] = u8(b);
    }
    if (planned < grants)
        return std::unexpected(busy ? Status::busy : Status::limit);

    // No remaining operation can reject a submission. The caller has
    // already checked the receiver, mailbox, sequence and reply credits.
    unsigned next = 0;
    deltas[cpu].live.credit(planned);
    for (unsigned r = 0; r < used; ++r) {
        const auto [region, first, end] = runs[r];
        region->retain(end - first);
        for (auto i = first; i < end; ++i) {
            grants_[i] =
                target.issue(plan[next++], Capability::reservation(*region, items[i].rights));
            if (!grants_[i])
                panic("missing grant slot");
        }
    }
    return grants;
}

Status Process::try_close_memory(Handle handle) {
    vm::RegionRef retired;
    const auto cpu = arch::cpu();
    LocalTable table(*gate, cpu, handles.lock(handle));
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
    remove_locked(*this, HandleTable::index(handle), *cap, cpu);
    return Status::ok;
}

Status Process::close(Handle handle) {
    RetiredRegions retired;
    TaskGuard state(Owner{*this});
    if (life != Life::running)
        return Status::cancelled;
    if (devices.io_lease && devices.io_lease == handle) {
        // Keep both the lease and the VM guard until every old bitmap
        // is unreachable. Another process cannot acquire these ports
        // during the drain. Resolve the capability again after re-entry.
        state.unlocked(Owner{*this}, [&] { space.residents().revoke(); });
        if (life != Life::running)
            return Status::cancelled;
    }
    return close(handle, retired, state);
}

Status Process::close(Handle handle, RetiredRegions &retired, TaskGuard &state) {
    auto *cap = lookup(handle);
    if (!cap)
        return Status::denied;
    if (cap->kind == Object::port && has(cap->rights, Rights::bind) && cap->port->binding()) {
        if (!cap->port->anonymous)
            return Status::busy;
        disconnect(*this, retired, state);
        cap = lookup(handle, Object::port);
        if (!cap)
            return Status::denied;
    }
    LeaseReleases leases;
    cap->clear(*this, HandleTable::index(handle), retired, leases);
    if (leases)
        state.unlocked(Owner{*this}, [&] { leases.drain(); });
    return Status::ok;
}

Status Process::inherit(Process &from, const Grant &source, Handle &out) {
    auto *cap = from.lookup(source.handle);
    if (!cap)
        return Status::denied;
    const auto accept = [&](Result<Handle> result) {
        if (!result)
            return result.error();
        out = *result;
        return Status::ok;
    };
    switch (cap->kind) {
    case Object::region:
        if (source.badge || !can_share(cap->rights, source.rights))
            return Status::denied;
        return accept(grant(*cap->region, source.rights));
    case Object::port:
        if (!has(cap->rights, Rights::bind | Rights::transfer | source.rights) ||
            (source.rights != Rights::send &&
             (!from.initial() || source.badge ||
              source.rights != (Rights::send | Rights::transfer | Rights::bind))))
            return Status::denied;
        return accept(grant(*cap->port, source.badge, source.rights));
    case Object::io_ports:
    case Object::interrupt:
    case Object::pci:
        // A transfer-only lease lets a constructor issue a use handle
        // without granting it access to the device itself.
        if (source.badge || !has(cap->rights, Rights::transfer) ||
            (source.rights != Rights::use &&
             (!from.initial() || source.rights != Rights::transfer)))
            return Status::denied;
        return accept(
            install(*this, {.kind = cap->kind, .rights = source.rights, .device = cap->device}));
    default:
        return Status::denied;
    }
}

Result<Handle> make_port(Process &process, PortMode mode) {
    const bool bind = mode != PortMode::detached;
    if (bind && process.endpoint.listener)
        return std::unexpected(Status::conflict);
    const bool anonymous = mode == PortMode::anonymous;
    auto owned = Ports::take();
    if (!owned)
        return std::unexpected(Status::no_memory);
    auto &port = *owned;
    port.anonymous = anonymous;
    const auto rights = Rights::send | Rights::bind;
    auto handle = process.grant(port, 0, anonymous ? rights : rights | Rights::transfer);
    if (!handle)
        return std::unexpected(handle.error());
    (void)owned.release();
    if (bind) {
        if (!port.bind(process))
            panic("duplicate port binding");
        process.endpoint.listener = &port;
        port.publish(true);
    }
    return handle;
}

Result<Handle> Process::create_lease(Handle handle) {
    const auto *source = lookup(handle, Object::port);
    if (!source || !has(source->rights, Rights::send))
        return std::unexpected(Status::denied);
    return install(*this,
                   {.kind = Object::lease_slot, .rights = Rights::none, .port = source->port});
}

Result<Handle> Process::memory(usize pages, MemoryMode mode) {
    if (mode != MemoryMode::shared && mode != MemoryMode::exclusive)
        return std::unexpected(Status::invalid);
    if (!pages || pages >= vm::user_end / page_size)
        return std::unexpected(Status::invalid);
    if (!space.can_allocate())
        return std::unexpected(Status::no_memory);
    auto object = Region::create(pages * page_size);
    if (!object)
        return std::unexpected(Status::no_memory);
    object->exclusive = mode == MemoryMode::exclusive;
    // Allocate before admission. A failed publication drops the private
    // reference only after the table guard and admission have gone away.
    const Capability next{
        .kind = Object::region, .rights = Rights::memory_all, .region = object.get()};
    const auto cpu = arch::cpu();
    const auto first = cpu % HandleTable::count;
    const auto stripes = handles.segments() ? HandleTable::count : 0u;
    for (unsigned i = 0; i < stripes; ++i) {
        const auto b = (first + i) % HandleTable::count;
        auto &bank = handles.bank(b);
        if (bank.full_hint())
            continue;
        LocalTable table(*gate, cpu, bank.lock);
        if (!table)
            break;
        if (life != Life::running)
            return std::unexpected(Status::cancelled);
        if (auto handle = handles.issue(b, next)) {
            deltas[cpu].live.credit();
            (void)object.release();
            return handle;
        }
    }
    // Recheck apparent exhaustion at a single point in time. A remote
    // close could have freed a previously visited bank during the scan.
    TaskGuard state(Owner{*this});
    if (life != Life::running)
        return std::unexpected(Status::cancelled);
    auto handle = handles.install(first, next);
    if (!handle)
        return std::unexpected(handle.error());
    deltas[cpu].live.credit();
    (void)object.release();
    return handle;
}

Result<u64> Process::map_into(vm::Space &target, const MapRequest &request) {
    if (!request.memory)
        return target.map(request, {}, Access::all);
    Guard table(handles.lock(request.memory));
    auto *cap = lookup(request.memory, Object::region);
    const auto external = &target != &space;
    const auto required = external ? Rights::read | Rights::transfer : Rights::read;
    if (!cap || !has(cap->rights, required))
        return std::unexpected(Status::denied);
    const auto maximum = has(cap->rights, Rights::write) ? Access::read_write : Access::read;
    if (!allows(maximum, request.access))
        return std::unexpected(Status::denied);
    vm::RegionRef object{cap->region};
    table.reset();
    return target.map(request, static_cast<vm::RegionRef &&>(object),
                      external ? request.access : maximum);
}
} // namespace kernel
