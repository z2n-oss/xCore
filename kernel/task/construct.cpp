#include "construct.hpp"
#include "process.hpp"

namespace kernel {
namespace {
using namespace xc::abi;

// Each operation is captured once. Neither a user pointer nor a user
// descriptor survives in the published address space.
template <class T> Status apply(vm::Space &source, Input<T> list, auto visit) {
    if (list.address > vm::user_end || list.count > (vm::user_end - list.address) / sizeof(T))
        return Status::invalid;
    for (u64 i = 0; i < list.count; ++i) {
        T item;
        if (!source.fetch(list.address + i * sizeof(T), item))
            return Status::fault;
        if (auto rc = visit(item); rc != Status::ok)
            return rc;
    }
    return Status::ok;
}

Status initialize(vm::Space &source, vm::Space &space, const Placement &p) {
    if (!p.bytes || p.offset >= p.length || p.bytes > p.length - p.offset ||
        p.from >= vm::user_end || p.bytes > vm::user_end - p.from ||
        !allows(p.access, Access::read))
        return Status::invalid;
    const auto start = p.address + p.offset;
    const auto stable = source.immutable(p.from, p.bytes);
    vm::Area area{p.address, p.address + p.length, p.access, p.access, vm::Use::image};
    if (stable.size) {
        area.bytes = {vm::direct<u8>(stable.start), stable.size};
        area.data_address = start;
    }
    const auto rc = space.insert(area);
    if (rc != Status::ok || stable.size)
        return rc;
    // For a mutable source, capture only the initialized bytes. The draft
    // exclusively owns its private frames even for a final read-only area.
    for (u64 offset = 0; offset < p.bytes;) {
        const auto pa = space.physical(start + offset);
        if (!pa)
            return Status::no_memory;
        const auto count = min(page_size - pa % page_size, p.bytes - offset);
        if (!source.copy_from(vm::direct(pa), p.from + offset, count))
            return Status::fault;
        offset += count;
    }
    return Status::ok;
}

Status place(Process &creator, vm::Space &space, const Placement &p) {
    if (!p.length || p.address < vm::user_min || p.address >= vm::user_end ||
        (p.address | p.length) % page_size || p.length > vm::user_end - p.address ||
        !valid_access(p.access))
        return Status::invalid;
    switch (p.source) {
    case Source::zero:
        if (p.from || p.offset || p.bytes)
            return Status::invalid;
        return space.insert(
            {p.address, p.address + p.length, p.access, p.access, vm::Use::anonymous});
    case Source::bytes:
        return initialize(creator.space, space, p);
    case Source::shared: {
        if (!p.from || p.bytes)
            return Status::invalid;
        auto mapped = creator.map_into(space, {.length = p.length,
                                               .address = p.address,
                                               .offset = p.offset,
                                               .memory = Handle{p.from},
                                               .access = p.access});
        return mapped ? Status::ok : mapped.error();
    }
    case Source::snapshot: {
        if (p.bytes || p.offset)
            return Status::invalid;
        auto mapped = creator.space.snapshot_into(space, p.from, p.length, p.address, p.access);
        return mapped ? Status::ok : mapped.error();
    }
    }
    return Status::invalid;
}
} // namespace

Status construct(Process &creator, vm::Space &space, const abi::Launch &plan,
                 abi::Initial &initial) {
    auto &source = creator.space;
    auto status = apply(source, plan.placements,
                        [&](const abi::Placement &p) { return place(creator, space, p); });
    if (status != Status::ok)
        return status;

    // Never allow a failed transaction to leave writes in a shared object.
    status = apply(source, plan.writes, [&](const abi::Write &patch) {
        const auto *area = space.lookup(patch.address);
        if (!area || area->object || area->end - patch.address < sizeof(patch.value) ||
            !allows(area->access, Access::write))
            return Status::denied;
        return space.store(patch.address, patch.value) ? Status::ok : Status::no_memory;
    });
    if (status != Status::ok)
        return status;
    status = apply(source, plan.seals, [&](const abi::Seal &seal) {
        return space.protect(seal.address, seal.length, seal.access, true);
    });
    if (status != Status::ok)
        return status;

    if (plan.view.count) {
        auto view = source.immutable(plan.view.address, plan.view.count);
        if (!view.valid())
            return Status::denied;
        auto base = space.expose(view, vm::Use::immutable);
        if (!base)
            return base.error();
        initial.view = *base;
        initial.view_bytes = view.size;
    }
    return Status::ok;
}
} // namespace kernel
