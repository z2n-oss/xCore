#include "core.hpp"

namespace kernel {

namespace {
Port ports[max_processes];

Handle install(Process &process, Object type, u32 badge, Rights rights, void *object) {
    for (u32 i = 0; i < max_handles; ++i) {
        auto &cap = process.handles[i];
        if (cap.kind != Object::none || cap.generation >= 0x7fffff)
            continue;
        ++cap.generation;
        cap.kind = type;
        cap.rights = rights;
        cap.badge = badge;
        if (type == Object::port) {
            cap.port = static_cast<Port *>(object);
            ++cap.port->refs;
        } else {
            cap.region = static_cast<Region *>(object);
            cap.region->retain();
        }
        ++stats.handles;
        return Handle{(cap.generation << 8) | (i + 1)};
    }
    return {};
}
} // namespace

void Capability::clear() {
    if (kind == Object::none)
        return;
    if (kind == Object::region)
        region->drop();
    if (kind == Object::port)
        --port->refs;
    kind = Object::none;
    --stats.handles;
}

Capability *Process::lookup(Handle handle, Object type) {
    const auto index = (handle.value & 255) - 1;
    if (index >= max_handles)
        return nullptr;
    auto &cap = handles[index];
    return cap.generation == (handle.value >> 8) && cap.kind == type ? &cap : nullptr;
}

Handle Process::grant(Port &port, u32 badge) {
    return install(*this, Object::port, badge, Rights::none, &port);
}

Handle Process::grant(Region &region, Rights rights) {
    return install(*this, Object::region, 0, rights, &region);
}

Status Process::close(Handle handle) {
    auto *cap = lookup(handle, Object::port);
    if (!cap)
        cap = lookup(handle, Object::region);
    if (!cap)
        return Status::denied;
    cap->clear();
    return Status::ok;
}

Status Process::inherit(Process &from, const Grant &source, Handle &out) {
    if (auto *cap = from.lookup(source.handle, Object::region)) {
        if (!has(cap->rights, Rights::transfer) || !has(cap->rights, source.rights) ||
            !has(source.rights, Rights::read))
            return Status::denied;
        out = grant(*cap->region, source.rights);
    } else if (auto *cap = from.lookup(source.handle, Object::port); cap && from.supervisor) {
        out = grant(*cap->port, source.badge);
    } else {
        return Status::denied;
    }
    return out ? Status::ok : Status::limit;
}

i64 make_port(Process &process, bool bind) {
    if (bind && process.listener)
        return result(Status::conflict);
    if (!process.supervisor)
        return result(Status::denied);
    for (auto &port : ports) {
        if (port.refs || port.server)
            continue;
        auto handle = process.grant(port, 0);
        if (bind && handle) {
            port.server = &process;
            process.listener = &port;
        }
        return handle ? handle.value : result(Status::limit);
    }
    return result(Status::limit);
}

i64 Process::memory(usize pages) {
    if (!pages || pages >= vm::user_end / page_size)
        return result(Status::invalid);
    if (!space.can_allocate())
        return result(Status::no_memory);
    auto *object = Region::create(pages * page_size);
    if (!object)
        return result(Status::no_memory);
    auto handle = grant(*object, Rights::all);
    object->drop();
    return handle ? i64(handle.value) : result(Status::limit);
}

i64 Process::map(const MapRequest &request) {
    if (!request.memory)
        return space.map(request, nullptr, Access::all);
    auto *cap = lookup(request.memory, Object::region);
    if (!cap || !has(cap->rights, Rights::read))
        return result(Status::denied);
    const auto maximum = has(cap->rights, Rights::write) ? Access::read_write : Access::read;
    return space.map(request, cap->region, maximum);
}
} // namespace kernel
