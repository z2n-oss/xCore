#include "handles.hpp"
#include "diag/trace.hpp"

namespace kernel {
// The ordered owner is the only grower. Readers pin an existing slot
// with its bank lock. Publish the new range after initializing every
// slot, filter and free-list link, including a partial policy segment.
Status HandleTable::append() {
    const auto n = segments_;
    const auto base = u64(n) * per_segment;
    if (n && base >= limits_.slots)
        return Status::limit;
    Segment *page;
    if (!n) {
        const auto pa = vm::metadata_frame();
        if (!pa)
            return Status::no_memory;
        root_.reset(::new (vm::direct(pa)) Root{});
        page = &root_->first;
    } else {
        const auto level = tier(n);
        const auto pa = tree_[level].frame(n, capacity(level), true);
        if (!pa)
            return Status::no_memory;
        page = ::new (vm::direct(pa)) Segment{};
    }
    for (unsigned i = 0; i < count; ++i) {
        auto &group = page->groups[i];
        group.base = u32(base + i * width);
        if (u64(group.base) + width > limits_.slots)
            for (unsigned j = 0; j < width; ++j)
                if (group.base + j >= limits_.slots)
                    group.vacant.erase(j);
        if (group.vacant.first() != width)
            bank(i).include(group);
    }
    __atomic_store_n(&segments_, n + 1, __ATOMIC_RELEASE);
    return Status::ok;
}

Status HandleTable::prepare(HandleLimits limits) {
    if (segments_)
        panic("reinitializing a live handle table");
    limits_ = limits;
    return append();
}

void HandleTable::reset() {
    // No assignment or reference can use this process any longer.
    // Destruction returns the tier pages and then the first segment.
    this->~HandleTable();
    ::new (this) HandleTable{};
}

Status HandleTable::inherit(const HandleTable &parent) {
    if (segments_)
        panic("inheriting into a live handle table");
    if (!parent.segments_)
        return prepare(parent.limits_);
    limits_ = parent.limits_;
    for (u32 n = 0; n < parent.segments_; ++n) {
        if (auto status = append(); status != Status::ok) {
            reset();
            return status;
        }
    }
    // A failed allocation never copies references. Rebuild the child's
    // non-full lists from its own pages after the last possible failure.
    for (unsigned b = 0; b < count; ++b)
        bank(b).first_ = nullptr;
    for (u32 n = 0; n < segments_; ++n) {
        auto &copy = segment(n);
        const auto &from = parent.segment(n);
        for (unsigned b = 0; b < count; ++b) {
            auto &group = copy.groups[b];
            group = from.groups[b];
            group.next = nullptr;
            if (group.vacant.first() != width)
                bank(b).include(group);
        }
    }
    next = parent.next;
    return Status::ok;
}

Handle HandleTable::issue(unsigned b, Capability value) {
    auto &stripe = bank(b);
    auto *part = stripe.first_;
    if (!part)
        return {};
    const auto offset = part->vacant.take();
    if (offset == width)
        panic("empty handle group");
    if (part->vacant.first() == width)
        __atomic_store_n(&stripe.first_, part->next, __ATOMIC_RELAXED);
    trace::record(trace::Op::handle, 0, offset, width);
    auto &cap = part->entries[offset];
    const auto version = cap.generation + 1;
    value.generation = (value.generation & Capability::reserved) | version;
    cap = value;
    if (cap.kind == Object::port && !part->ports.give(offset))
        panic("duplicate port slot");
    return encode(part->base + offset, version);
}

// A writer may wait for one bank. Allocate pages before acquiring it.
// A new group can still be partial under policy.
Result<Handle> HandleTable::install(unsigned first, Capability value) {
    for (;;) {
        if (segments_) {
            for (unsigned i = 0; i < count; ++i) {
                const auto b = (first + i) % count;
                auto &stripe = bank(b);
                if (stripe.full_hint())
                    continue;
                Guard guard(stripe.lock);
                return issue(b, value);
            }
        }
        if (auto status = append(); status != Status::ok)
            return std::unexpected(status);
    }
}

void HandleTable::vacate(u32 index) {
    auto &part = group(index);
    const auto offset = index % width;
    auto &cap = part.entries[offset];
    if (cap.kind == Object::port && !part.ports.erase(offset))
        panic("missing port slot");
    cap.kind = Object::none;
    cap.generation &= ~Capability::reserved;
    if (cap.generation == Capability::last_generation)
        return;
    const bool full = part.vacant.first() == width;
    if (!part.vacant.give(offset))
        panic("vacant handle slot");
    if (full)
        bank(stripe(index)).include(part);
}
} // namespace kernel
