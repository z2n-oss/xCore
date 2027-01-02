#include "handles.hpp"
#include "diag/trace.hpp"

namespace kernel {
// The ordered owner is the only grower. Readers pin an existing slot
// with its bank lock. Publish the new range after initializing every
// slot, filter and free-list link, including a partial policy segment.
Status HandleTable::append(const Segment *snapshot) {
    const auto n = segments_;
    const auto base = u64(n) * per_segment;
    if (n && base >= limits_.slots)
        return Status::limit;
    Segment *page;
    if (!n) {
        const auto pa = vm::metadata_frame();
        if (!pa)
            return Status::no_memory;
        root_.reset(snapshot ? ::new (vm::direct(pa)) Root{.banks = {}, .first = *snapshot}
                             : ::new (vm::direct(pa)) Root{});
        page = &root_->first;
    } else {
        const auto pa = tail_.append(n);
        if (!pa)
            return Status::no_memory;
        page =
            snapshot ? ::new (vm::direct(pa)) Segment(*snapshot) : ::new (vm::direct(pa)) Segment{};
    }
    for (unsigned i = 0; i < count; ++i) {
        auto &group = page->groups[i];
        if (snapshot) {
            group.next = nullptr;
        } else {
            group.base = u32(base + i * width);
            if (u64(group.base) + width > limits_.slots)
                for (unsigned j = 0; j < width; ++j)
                    if (group.base + j >= limits_.slots)
                        group.vacant.erase(j);
        }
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

void HandleTable::pop() {
    auto *entry = cold_;
    cold_ = entry->next;
    Histories::put(entry);
}

HandleTable::~HandleTable() {
    while (cold_)
        pop();
}

Status HandleTable::restore() {
    vm::MetadataFrame frame{vm::metadata_frame()};
    if (!frame)
        return Status::no_memory;
    auto *page = ::new (vm::direct(frame.get())) Segment{};
    const auto n = cold_->number;
    for (unsigned b = 0; b < count; ++b) {
        auto &group = page->groups[b];
        group.base = n * per_segment + b * width;
        for (unsigned i = 0; i < width; ++i)
            group.entries[i].generation = cold_->versions[b * width + i];
    }
    // The slot numbers were already in range. A bank reader may see
    // the page as soon as it is linked, so publish complete entries.
    if (tail_.append(n, frame.get()) != frame.get())
        return Status::no_memory;
    (void)frame.release();
    for (unsigned b = 0; b < count; ++b)
        bank(b).include(page->groups[b]);
    pop();
    return Status::ok;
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
    // The child is still private. Its copied pointers are borrowed
    // until every page exists and the caller retains the live objects.
    ScopeExit rollback{[&] { reset(); }};
    for (auto *old = parent.cold_; old; old = old->next) {
        auto entry = histories_.take();
        if (!entry)
            return Status::no_memory;
        *entry = *old;
        entry->next = cold_;
        cold_ = entry.release();
    }
    for (u32 n = 0; n < parent.segments_; ++n) {
        const auto *from = parent.segment(n);
        if (!from) {
            ++segments_;
        } else if (n && from->vacant()) {
            auto entry = histories_.take();
            if (!entry)
                return Status::no_memory;
            entry->number = n;
            for (unsigned b = 0; b < count; ++b)
                for (unsigned i = 0; i < width; ++i)
                    entry->versions[b * width + i] = from->groups[b].entries[i].generation;
            entry->next = cold_;
            cold_ = entry.release();
            ++segments_;
        } else if (auto status = append(from); status != Status::ok) {
            return status;
        }
    }
    rollback.release();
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
        if (auto status = cold_ ? restore() : append(); status != Status::ok)
            return std::unexpected(status);
    }
}

void HandleTable::vacate(u32 index, Capability &cap) {
    // The checked slot already pins its metadata page. Only the root
    // shares its page with the bank headers. Tail segments start at
    // the page boundary, so close needs no second directory lookup.
    auto &page = index < per_segment
                     ? root_->first
                     : *reinterpret_cast<Segment *>(align_down(reinterpret_cast<u64>(&cap)));
    auto &part = page.groups[stripe(index)];
    const auto offset = index % width;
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
