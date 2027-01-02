#include "diag/trace.hpp"
#include "log.hpp"
#include "vm.hpp"
#include <xc/memory.hpp>

namespace kernel::vm {
void initialize_cpus(unsigned count) {
    initialize_frame_arenas(count);
    counters.per_cpu.initialize(count);
    Region::initialize(count);
    Shootdown::initialize(count);
}

namespace {

void retire(Area *area) {
    if (area->use == Use::storage)
        area->object->detach();
    Areas::put(area);
}

bool valid_range(u64 base, u64 length) {
    return base >= user_min && base < user_end && length && length <= user_end - base &&
           (base | length) % page_size == 0;
}

} // namespace

Reservation::~Reservation() {
    if (begin_ != cursor_ && space_.unmap(begin_, cursor_ - begin_, true) != Status::ok)
        panic("mapping rollback failed");
}

Area *Space::split(Area &left, Areas::Item right, u64 position) {
    *right = left;
    right->begin = position;
    right->joins_previous = true;
    right->offset += position - left.begin;
    ranges_.resize(&left, position);
    if (!ranges_.insert(right.get()))
        panic("overlapping interval split");
    trace::record(trace::Op::resize, root(), left.begin, position);
    trace::record(trace::Op::insert, root(), right->begin, right->end);
    return right.release();
}

bool Space::create(bool system) {
    if (root())
        return false;
    system_ = system;
    return can_allocate() && pages_.create();
}

void Space::destroy() {
    if (root())
        trace::record(trace::Op::close, root());
    pages_.destroy();
    // Index links are intrusive. Skip rebalancing during whole-space teardown.
    for (auto *node = ranges_.first(); node;) {
        auto *old = node;
        node = node->next;
        retire(old);
    }
    ranges_.reset();
    recent_ = nullptr;
    system_ = false;
}

const Area *Space::lookup(u64 va) {
    trace::record(trace::Op::lookup, root(), va);
    if (recent_ && va >= recent_->begin && va < recent_->end)
        return recent_;
    auto *area = ranges_.lookup(va);
    if (area)
        recent_ = area;
    return area;
}

u64 Space::find(u64 length, u64 alignment, u64 phase, u64 minimum) const {
    if (!valid_alignment(alignment, phase) || !valid_range(user_min, length) || minimum >= user_end)
        return 0;
    trace::record(trace::Op::gap, root(), length, alignment, phase, minimum);
    return ranges_.find({length, alignment, phase, minimum});
}

Status Space::insert(Area area) {
    if (!valid_range(area.begin, area.end - area.begin) || !valid_access(area.access) ||
        !allows(area.maximum, area.access))
        return Status::invalid;
    auto node = can_allocate() ? areas_.take() : Areas::Item{};
    if (!node) {
        auto *next = ranges_.lower(area.begin);
        return next && next->begin < area.end ? Status::conflict : Status::no_memory;
    }
    *node = static_cast<Area &&>(area);
    if (node->use == Use::storage && !node->object->attach())
        return Status::busy;
    if (!ranges_.insert(node.get())) {
        if (node->use == Use::storage)
            node->object->detach();
        trace::record(trace::Op::lower, root(), area.begin);
        return Status::conflict;
    }
    trace::record(trace::Op::insert, root(), node->begin, node->end);
    (void)node.release();
    return Status::ok;
}

// The owner guarantees that these boot-lifetime frames outlive every
// address space. Fork inherits their addresses and never takes a COW copy.
Result<u64> Space::expose(boot::Range range, Use use) {
    if ((use != Use::immutable && use != Use::borrowed) || !range.valid())
        return std::unexpected(Status::invalid);
    const auto base = find(range.size);
    if (!base)
        return std::unexpected(Status::no_memory);
    const auto status =
        insert({base, base + range.size, Access::read, Access::read, use, false, {}, range.start});
    if (status != Status::ok)
        return std::unexpected(status);
    return base;
}

// Only permanently pinned, immutable bytes can be used to initialize
// a private page on a later fault. A read-only mapping may still have
// a mutable owner, as with the clock.
boot::Range Space::immutable(u64 address, u64 bytes) {
    const auto *area = lookup(address);
    if (!area || area->use != Use::immutable || bytes > area->end - address)
        return {};
    return {area->offset + (address - area->begin), bytes};
}

Result<u64> Space::map(const abi::MapRequest &request, RegionRef object, Access maximum) {
    if (!valid_access(request.access) || !valid_alignment(request.alignment, request.phase) ||
        request.offset % page_size || (!object && request.offset))
        return std::unexpected(Status::invalid);
    if (!allows(maximum, request.access))
        return std::unexpected(Status::denied);
    u64 length = request.length;
    if (object) {
        if (request.offset >= object->length || length > object->length - request.offset)
            return std::unexpected(Status::invalid);
        if (!length)
            length = object->length - request.offset;
    }
    if (!valid_range(user_min, length))
        return std::unexpected(Status::invalid);
    u64 base = request.address;
    if (base && (!valid_range(base, length) || base % request.alignment != request.phase))
        return std::unexpected(Status::invalid);
    if (!base)
        base = find(length, request.alignment, request.phase);
    if (!base)
        return std::unexpected(Status::no_memory);
    auto use = object ? Use::shared : Use::anonymous;
    if (object && object->exclusive) {
        if (length != object->length || request.access != Access::read_write)
            return std::unexpected(Status::denied);
        use = Use::storage;
    }
    auto status = insert({base, base + length, request.access, maximum, use, false,
                          static_cast<RegionRef &&>(object), request.offset});
    if (status != Status::ok)
        return std::unexpected(status);
    return base;
}

Result<u64> Space::storage_page(u64 address, abi::PageOp operation) {
    if (address % page_size)
        return std::unexpected(Status::invalid);
    const auto *area = lookup(address);
    if (!area || area->use != Use::storage)
        return std::unexpected(Status::denied);
    auto &index = area->object->pages.exclusive();
    const auto capacity = area->object->length / page_size;
    const auto page = (address - area->begin) / page_size;
    switch (operation) {
    case abi::PageOp::discard: {
        // The sole mapping and VM guard exclude new page-table edits.
        // Wait for stale readers before releasing any backing frame.
        {
            Retirement retire_page(pages_, address, address + page_size, Access::none, true);
        }
        index.discard(page);
        return 0;
    }
    case abi::PageOp::next: {
        const auto found = index.next(page, capacity);
        if (found == capacity)
            return std::unexpected(Status::missing);
        address = area->begin + found * page_size;
        break;
    }
    case abi::PageOp::populate:
        break;
    default:
        return std::unexpected(Status::invalid);
    }
    const bool fresh = operation == abi::PageOp::populate && !index.lookup(page, capacity);
    if (!physical(address, Access::read_write)) {
        // A page-table allocation may fail after allocating new backing.
        if (fresh)
            index.discard(page);
        return std::unexpected(Status::no_memory);
    }
    return address;
}

void Space::coalesce(Area *first, u64 end) {
    auto *left = first->previous ? first->previous : first;
    while (left->next && left->next->begin <= end) {
        auto *right = left->next;
        if (right->joins_previous && left->managed() && left->use == right->use &&
            left->end == right->begin && left->access == right->access &&
            left->maximum == right->maximum && left->object == right->object &&
            (!left->object || left->offset + left->end - left->begin == right->offset) &&
            left->bytes.data == right->bytes.data && left->bytes.size == right->bytes.size &&
            left->data_address == right->data_address) {
            trace::record(trace::Op::erase, root(), right->begin);
            trace::record(trace::Op::resize, root(), left->begin, right->end);
            ranges_.erase(right);
            ranges_.resize(left, right->end);
            Areas::put(right);
        } else {
            left = right;
        }
    }
}

RetiredAreas::~RetiredAreas() {
    while (head_) {
        auto *area = head_;
        head_ = head_->next;
        retire(area);
    }
}

Status Space::change(u64 base, u64 length, Access access, bool erase, bool internal, bool seal,
                     RetiredAreas *removed) {
    if (!valid_range(base, length) || !valid_access(access))
        return Status::invalid;
    const auto end = base + length;
    trace::record(trace::Op::lower, root(), base);
    auto *first = ranges_.lower(base);

    // Preflight every interval and both potential splits before editing
    // anything. A hole, insufficient rights or OOM leaves the range intact.
    auto *last = first;
    bool edit = erase;
    for (auto cursor = base;; last = last->next) {
        if (!last || last->begin > cursor)
            return Status::missing;
        if (last->use == Use::storage) {
            if (!erase || base > last->begin || end < last->end)
                return Status::denied;
        } else if ((!internal && !last->managed()) || !allows(last->maximum, access))
            return Status::denied;
        edit |= last->access != access || (seal && last->maximum != access);
        cursor = last->end;
        if (cursor >= end)
            break;
    }
    // Even a no-op must first validate the entire interval and authority.
    if (!edit)
        return Status::ok;
    auto prefix = first->begin < base ? areas_.take() : Areas::Item{};
    if (first->begin < base && !prefix)
        return Status::no_memory;
    auto suffix = last->end > end ? areas_.take() : Areas::Item{};
    if (last->end > end && !suffix)
        return Status::no_memory;
    recent_ = nullptr;
    if (prefix) {
        auto *right = split(*first, static_cast<Areas::Item &&>(prefix), base);
        if (last == first)
            last = right;
        first = right;
    }
    if (suffix)
        split(*last, static_cast<Areas::Item &&>(suffix), end);
    // Reverse destruction waits for translation retirement before dropping
    // the final area reference. The caller may pin areas across cancellation.
    RetiredAreas local;
    Retirement retired{pages_, base, end, access, erase};
    if (erase) {
        for (auto *node = first; node != last->next; node = node->next)
            trace::record(trace::Op::erase, root(), node->begin);
        if (last->next)
            last->next->joins_previous = false;
        ranges_.erase(first, last);
        (removed ? *removed : local).add(first, last);
    } else {
        for (auto *node = first; node != last->next; node = node->next) {
            node->access = access;
            if (seal)
                node->maximum = access;
        }
        coalesce(first, end);
    }
    return Status::ok;
}

bool Space::clone_into(Space &child) {
    // The child stays private until all parent write permissions retire.
    // A writer faulting meanwhile cannot pass this address-space lock.
    PageTable::Sharing sharing(pages_);
    for (auto *area = ranges_.first(); area; area = area->next) {
        if (area->use == Use::ring || area->use == Use::startup || area->use == Use::storage)
            continue;
        if (child.insert(*area) != Status::ok)
            return false;
        if (!area->object && !area->borrowed() &&
            !sharing.copy(area->begin, area->end, child.pages_, area->begin, area->access))
            return false;
    }
    return true;
}

Result<u64> Space::snapshot_into(Space &target, u64 base, u64 length, u64 dest, Access access) {
    const bool external = this != &target;
    if (!valid_range(base, length) || (dest && !valid_range(dest, length)))
        return std::unexpected(Status::invalid);
    const u64 end = base + length;
    for (auto va = base; va < end;) {
        const auto *area = lookup(va);
        if (!area)
            return std::unexpected(Status::missing);
        if (area->use != Use::anonymous || (external && !allows(area->access, access)))
            return std::unexpected(Status::denied);
        va = area->end;
    }
    if (!dest)
        dest = target.find(length);
    else if (auto *after = target.ranges_.lower(dest); after && after->begin < dest + length)
        return std::unexpected(Status::conflict);
    if (!dest || !target.can_allocate())
        return std::unexpected(Status::no_memory);
    Reservation pending(target, dest);
    // Share only frame references while peers can still store to the old
    // pages. The last invalidation is the snapshot's commit point. Also
    // flush on failure, before rolling back a partially installed view.
    PageTable::Sharing sharing(pages_);
    for (auto cursor = base; cursor < end;) {
        const auto *source = lookup(cursor);
        const auto limit = min(source->end, end);
        const auto start = pending.cursor();
        const auto granted = external ? access : source->access;
        if (!pending.append(limit - cursor, granted, external ? access : source->maximum,
                            Use::anonymous) ||
            !sharing.copy(cursor, limit, target.pages_, start, granted))
            return std::unexpected(Status::no_memory);
        cursor = limit;
    }
    pending.commit();
    return dest;
}

u64 Space::populate(const Area &area, u64 page) {
    if (!can_allocate())
        return 0;
    const auto offset = area.offset + page - area.begin;
    const auto owned = !area.object && !area.borrowed();
    OwnedFrame frame{owned ? allocate() : 0};
    const auto pa = area.object ? area.object->frame(offset, true) : owned ? frame.get() : offset;
    if (!pa)
        return 0;
    if (area.bytes.size) {
        const auto begin = max(page, area.data_address);
        const auto end = min(page + page_size, area.data_address + area.bytes.size);
        if (begin < end)
            memcpy(direct(pa) + (begin - page), area.bytes.data + (begin - area.data_address),
                   end - begin);
    }
    if (!pages_.insert(page, pa, area.access, owned))
        return 0;
    (void)frame.release();
    counters.local().demand_faults.add();
    return pa;
}

u64 Space::physical(u64 va, Access needed) {
    const auto *area = lookup(va);
    if (!area || !allows(area->access, needed))
        return 0;
    const auto page = align_down(va);
    const auto resident = pages_.acquire(page, allows(needed, Access::write), system_);
    if (resident)
        return *resident + (va - page);
    if (resident.error() != Status::missing)
        return 0;
    const auto pa = populate(*area, page);
    return pa ? pa + (va - page) : 0;
}

bool Space::fault(u64 va, u64 error) {
    if (!(error & 4) || (error & 8))
        return false;
    return physical(va, error & 16 ? Access::execute : error & 2 ? Access::write : Access::read);
}

bool Space::copy_from(void *output, u64 address, usize length) {
    if (address >= user_end || length > user_end - address)
        return false;
    for (usize off = 0; off < length;) {
        u64 pa = physical(address + off);
        if (!pa)
            return false;
        auto n = min(length - off, page_size - pa % page_size);
        memcpy(static_cast<u8 *>(output) + off, direct(pa), n);
        off += n;
    }
    return true;
}

bool Space::copy_to(u64 address, const void *input, usize length) {
    if (address >= user_end || length > user_end - address)
        return false;
    for (usize off = 0; off < length;) {
        u64 pa = physical(address + off, Access::write);
        if (!pa)
            return false;
        auto n = min(length - off, page_size - pa % page_size);
        memcpy(direct(pa), static_cast<const u8 *>(input) + off, n);
        off += n;
    }
    return true;
}
} // namespace kernel::vm
