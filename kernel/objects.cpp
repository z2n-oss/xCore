#include "core.hpp"

namespace kernel {
Region regions[max_regions];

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

void Region::retain() {
    ++refs;
}

void Region::drop() {
    if (!refs)
        panic("region reference underflow");
    if (--refs)
        return;
    for (u32 i = 0; i < count; ++i)
        vm::release(frames[i]);
    count = 0;
    --stats.memory_objects;
}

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
    if (!pages || pages > max_region_pages)
        return result(Status::invalid);
    // Preserve enough frames to run the supervisor and replace a failed service.
    if (vm::free_count() < pages + 2048)
        return result(Status::no_memory);
    for (auto &region : regions) {
        if (region.refs)
            continue;
        auto handle = grant(region, Rights::all);
        if (!handle)
            return result(Status::limit);
        ++stats.memory_objects;
        region.count = 0;
        for (usize i = 0; i < pages; ++i) {
            auto pa = vm::allocate();
            if (!pa) {
                close(handle);
                return result(Status::no_memory);
            }
            region.frames[region.count++] = pa;
        }
        return handle.value;
    }
    return result(Status::limit);
}

i64 Process::map(Handle handle, bool writable) {
    auto *cap = lookup(handle, Object::region);
    if (!cap || !has(cap->rights, Rights::read) || (writable && !has(cap->rights, Rights::write)))
        return result(Status::denied);
    auto &region = *cap->region;
    for (u32 i = 0; i < max_mappings; ++i) {
        auto &mapping = mappings[i];
        if (mapping.region)
            continue;
        const u64 base = vm::mapping_base + vm::mapping_stride * i;
        for (u32 j = 0; j < region.count; ++j) {
            if (!space.map(base + j * page_size, region.frames[j],
                           writable ? vm::write : vm::read)) {
                space.unmap(base, j);
                return result(Status::no_memory);
            }
        }
        region.retain();
        mapping = {&region, base};
        return base;
    }
    return result(Status::limit);
}

Status Process::unmap(u64 base) {
    for (auto &mapping : mappings) {
        if (!mapping.region || mapping.base != base)
            continue;
        const auto length = mapping.region->count * page_size;
        for (auto &thread : threads) {
            if (thread.process == this && thread.phase == Phase::word && thread.word_va >= base &&
                thread.word_va - base < length)
                thread.unblock(result(Status::cancelled));
        }
        space.unmap(base, mapping.region->count);
        mapping.region->drop();
        mapping = {};
        return Status::ok;
    }
    return Status::missing;
}
} // namespace kernel
