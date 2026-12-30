#include "trace.hpp"
#include "core.hpp"

namespace kernel {

namespace {
// Anonymous listeners have an independent quota. A live send handle
// pins the slot even if the creating server has already gone away.
struct PortPool {
    Port ports[max_processes];
    Slots<max_processes> available;
};

constinit PortPool managed{}, local{};

Handle install(Process &process, Object type, u32 badge, Rights rights, void *object) {
    const auto i = process.vacant.take();
    trace::record(trace::Op::handle, 0, i, max_handles);
    if (i == max_handles)
        return {};
    Guard table(process.table_lock);
    auto &cap = process.handles[i];
    ++cap.generation;
    cap.kind = type;
    cap.rights = rights;
    cap.badge = badge;
    if (type == Object::port) {
        cap.port = static_cast<Port *>(object);
        ++cap.port->refs;
    } else if (type == Object::region) {
        cap.region = static_cast<Region *>(object);
        cap.region->retain();
    } else if (type == Object::io_ports || type == Object::interrupt) {
        cap.device = static_cast<Device *>(object);
        ++cap.device->refs;
        ++process.devices;
    }
    ++stats.handles;
    return Handle{(cap.generation << 8) | (i + 1)};
}
} // namespace

void Capability::clear(Process &owner, u32 index, RetiredRegions &retired) {
    if (kind == Object::none)
        return;
    const auto previous = kind;
    {
        // Make the slot invisible before dropping the reference. The
        // routing lock excludes installation until this slot is returned.
        Guard table(owner.table_lock);
        kind = Object::none;
    }
    if (previous == Object::region)
        retired.drop(*region);
    if (previous == Object::port && !--port->refs) {
        auto &pool = port->anonymous ? local : managed;
        pool.available.give(port - pool.ports);
    }
    if (previous == Object::io_ports || previous == Object::interrupt) {
        release_device(*device, owner, Handle{(generation << 8) | (index + 1)});
        --owner.devices;
    }
    // Exhausted generations never wrap to a previously valid handle.
    if (generation < 0x7fffff)
        owner.vacant.give(index);
    --stats.handles;
}

Capability *Process::lookup(Handle handle, Object type) {
    const auto index = (handle.value & 255) - 1;
    if (index >= max_handles)
        return nullptr;
    auto &cap = handles[index];
    if (cap.kind == Object::none || cap.generation != handle.value >> 8)
        return nullptr;
    return type == Object::none || cap.kind == type ? &cap : nullptr;
}

Handle Process::grant(Device &device) {
    return install(*this, device.range.kind, 0, Rights::use | Rights::transfer, &device);
}

Handle Process::authority() {
    return install(*this, Object::system, 0,
                   Rights::launch | Rights::manage | Rights::power | Rights::allocate_port |
                       Rights::hardware | Rights::boot_files,
                   nullptr);
}

bool Process::authorized(Handle handle, Rights rights) {
    auto *cap = lookup(handle, Object::system);
    return cap && has(cap->rights, rights);
}

Handle Process::grant(Port &port, u32 badge, Rights rights) {
    return install(*this, Object::port, badge, rights, &port);
}

Handle Process::grant(Region &region, Rights rights) {
    return install(*this, Object::region, 0, rights, &region);
}

Status Process::close(Handle handle) {
    RetiredRegions retired;
    TaskGuard state(scheduler_lock);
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
    return close(handle, retired);
}

Status Process::close(Handle handle, RetiredRegions &retired) {
    auto *cap = lookup(handle);
    if (!cap)
        return Status::denied;
    if (cap->kind == Object::port && cap->port->server && has(cap->rights, Rights::bind)) {
        if (!cap->port->anonymous)
            return Status::busy;
        disconnect(*this, retired);
    }
    cap->clear(*this, cap - handles, retired);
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
        out = install(*this, cap->kind, 0, source.rights, cap->device);
        break;
    default:
        return Status::denied;
    }
    return out ? Status::ok : Status::limit;
}

Result<Handle> make_port(Process &process, PortMode mode) {
    const bool bind = mode != PortMode::detached;
    if (bind && process.listener)
        return std::unexpected(Status::conflict);
    const bool anonymous = mode == PortMode::anonymous;
    auto &pool = anonymous ? local : managed;
    const auto slot = pool.available.take();
    if (slot == max_processes)
        return std::unexpected(Status::limit);
    ScopeExit undo{[&] { pool.available.give(slot); }};
    auto &port = pool.ports[slot];
    port = {.server = nullptr, .refs = 0, .published = false, .anonymous = anonymous};
    const auto rights = Rights::send | Rights::bind;
    auto handle = process.grant(port, 0, anonymous ? rights : rights | Rights::transfer);
    if (!handle)
        return std::unexpected(Status::limit);
    undo.release();
    if (bind) {
        port.server = &process;
        port.published = true;
        process.listener = &port;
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
    // Construct before publication. The local reference also outlives
    // the guard if the process stops or its handle table is full.
    TaskGuard state(scheduler_lock);
    if (life != Life::running)
        return std::unexpected(Status::cancelled);
    auto handle = grant(*object, Rights::memory_all);
    if (!handle)
        return std::unexpected(Status::limit);
    return handle;
}

Result<u64> Process::map(const MapRequest &request) {
    if (!request.memory)
        return space.map(request, {}, Access::all);
    Guard table(table_lock);
    auto *cap = lookup(request.memory, Object::region);
    if (!cap || !has(cap->rights, Rights::read))
        return std::unexpected(Status::denied);
    const auto maximum = has(cap->rights, Rights::write) ? Access::read_write : Access::read;
    vm::RegionRef object{cap->region};
    table.reset();
    return space.map(request, static_cast<vm::RegionRef &&>(object), maximum);
}
} // namespace kernel
