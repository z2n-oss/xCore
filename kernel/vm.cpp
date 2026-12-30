#include "trace.hpp"
#include "vm.hpp"
#include <xc/memory.hpp>

namespace kernel::vm {
namespace {
Pool<Area> areas;

bool valid_range(u64 base, u64 length) {
    return base >= user_min && base < user_end && length && length <= user_end - base &&
           (base | length) % page_size == 0;
}

bool valid_alignment(u64 alignment, u64 phase) {
    return alignment >= page_size && alignment <= user_end && !(alignment & (alignment - 1)) &&
           phase < alignment && phase % page_size == 0;
}

void drop(Area *area) {
    if (area->object)
        area->object->drop();
    areas.put(area);
}

void split(Area &left, Area *right, u64 position) {
    *right = left;
    if (right->object)
        right->object->retain();
    right->begin = position;
    right->offset += position - left.begin;
    left.end = position;
    left.next = right;
}
} // namespace

bool Space::create(bool system) {
    system_ = system;
    return can_allocate() && pages_.create();
}

void Space::destroy() {
    if (root())
        trace::record(trace::Op::close, root());
    pages_.destroy();
    while (head_) {
        auto *old = head_;
        head_ = old->next;
        drop(old);
    }
    recent_ = nullptr;
    system_ = false;
}

const Area *Space::lookup(u64 va) {
    trace::record(trace::Op::lookup, root(), va);
    if (recent_ && va >= recent_->begin && va < recent_->end)
        return recent_;
    for (auto *area = head_; area && area->begin <= va; area = area->next) {
        if (va < area->end) {
            recent_ = area;
            return area;
        }
    }
    return nullptr;
}

u64 Space::find(u64 length, u64 alignment, u64 phase, u64 minimum) const {
    if (!valid_alignment(alignment, phase) || !valid_range(user_min, length) || minimum >= user_end)
        return 0;
    trace::record(trace::Op::gap, root(), length, alignment, phase, minimum);
    const auto aligned = [&](u64 cursor) { return cursor + ((phase - cursor) & (alignment - 1)); };
    u64 cursor = aligned(max(minimum, user_min));
    for (auto *area = head_; area; area = area->next) {
        if (cursor + length <= area->begin)
            return cursor;
        if (cursor < area->end)
            cursor = aligned(area->end);
    }
    return cursor + length <= user_end ? cursor : 0;
}

Status Space::insert(Area area) {
    if (!valid_range(area.begin, area.end - area.begin) || !valid_access(area.access) ||
        !allows(area.maximum, area.access))
        return Status::invalid;
    trace::record(trace::Op::lower, root(), area.begin);
    auto **link = &head_;
    while (*link && (*link)->end <= area.begin)
        link = &(*link)->next;
    if (*link && (*link)->begin < area.end)
        return Status::conflict;
    if (!can_allocate())
        return Status::no_memory;
    auto *node = areas.take();
    if (!node)
        return Status::no_memory;
    if (area.object)
        area.object->retain();
    area.next = *link;
    *node = area;
    *link = node;
    trace::record(trace::Op::insert, root(), area.begin, area.end);
    return Status::ok;
}

Result<u64> Space::map(const abi::MapRequest &request, Region *object, Access maximum) {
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
    auto status = insert({base, base + length, request.access, maximum,
                          object ? Use::shared : Use::anonymous, object, request.offset});
    if (status != Status::ok)
        return std::unexpected(status);
    return base;
}

void Space::coalesce() {
    auto *left = head_;
    while (left && left->next) {
        auto *right = left->next;
        if (left->managed() && left->use == right->use && left->end == right->begin &&
            left->access == right->access && left->maximum == right->maximum &&
            left->object == right->object &&
            (!left->object || left->offset + left->end - left->begin == right->offset) &&
            left->bytes.data == right->bytes.data && left->bytes.size == right->bytes.size &&
            left->data_address == right->data_address) {
            trace::record(trace::Op::erase, root(), right->begin);
            trace::record(trace::Op::resize, root(), left->begin, right->end);
            left->end = right->end;
            left->next = right->next;
            drop(right);
        } else {
            left = right;
        }
    }
}

Status Space::change(u64 base, u64 length, Access access, bool erase, bool internal, bool seal) {
    if (!valid_range(base, length) || !valid_access(access))
        return Status::invalid;
    const auto end = base + length;
    trace::record(trace::Op::lower, root(), base);
    auto **link = &head_;
    while (*link && (*link)->end <= base)
        link = &(*link)->next;

    // Preflight every interval and both potential splits before editing
    // anything. A hole, insufficient rights or OOM leaves the range intact.
    auto *last = *link;
    for (auto cursor = base;; last = last->next) {
        if (!last || last->begin > cursor)
            return Status::missing;
        if ((!internal && !last->managed()) || !allows(last->maximum, access))
            return Status::denied;
        cursor = last->end;
        if (cursor >= end)
            break;
    }
    auto *first = *link;
    Area *prefix = first->begin < base ? areas.take() : nullptr;
    if (first->begin < base && !prefix)
        return Status::no_memory;
    Area *suffix = last->end > end ? areas.take() : nullptr;
    if (last->end > end && !suffix) {
        if (prefix)
            areas.put(prefix);
        return Status::no_memory;
    }
    recent_ = nullptr;
    if (prefix) {
        split(*first, prefix, base);
        trace::record(trace::Op::resize, root(), first->begin, base);
        trace::record(trace::Op::insert, root(), prefix->begin, prefix->end);
        link = &first->next;
        if (last == first)
            last = prefix;
    }
    if (suffix) {
        split(*last, suffix, end);
        trace::record(trace::Op::resize, root(), last->begin, end);
        trace::record(trace::Op::insert, root(), suffix->begin, suffix->end);
    }
    pages_.change(base, end, access, erase);
    while (*link && (*link)->begin < end) {
        auto *node = *link;
        if (erase) {
            trace::record(trace::Op::erase, root(), node->begin);
            *link = node->next;
            drop(node);
        } else {
            node->access = access;
            if (seal)
                node->maximum = access;
            link = &node->next;
        }
    }
    if (!erase)
        coalesce();
    return Status::ok;
}

bool Space::clone_into(Space &child) {
    synchronize(root());
    for (auto *area = head_; area; area = area->next) {
        if (area->use == Use::ring || area->use == Use::startup)
            continue;
        if (child.insert(*area) != Status::ok)
            return false;
        if (!area->object && area->use != Use::archive &&
            !pages_.share(area->begin, area->end, child.pages_, area->begin))
            return false;
    }
    return true;
}

Result<u64> Space::snapshot(u64 base, u64 length) {
    if (!valid_range(base, length))
        return std::unexpected(Status::invalid);
    const u64 end = base + length;
    for (auto va = base; va < end;) {
        const auto *area = lookup(va);
        if (!area)
            return std::unexpected(Status::missing);
        if (area->use != Use::anonymous)
            return std::unexpected(Status::denied);
        va = area->end;
    }
    const auto dest = find(length);
    if (!dest || !can_allocate())
        return std::unexpected(Status::no_memory);
    synchronize(root());
    u64 copied = 0;
    while (copied < length) {
        const auto *source = lookup(base + copied);
        const auto size = min(source->end, end) - (base + copied);
        const auto start = dest + copied;
        auto status =
            insert({start, start + size, source->access, source->maximum, Use::anonymous});
        if (status != Status::ok ||
            !pages_.share(base + copied, base + copied + size, pages_, start)) {
            if (status == Status::ok)
                copied += size;
            if (copied)
                unmap(dest, copied);
            return std::unexpected(Status::no_memory);
        }
        copied += size;
    }
    return dest;
}

u64 Space::populate(const Area &area, u64 page) {
    if (!can_allocate())
        return 0;
    const auto offset = area.offset + page - area.begin;
    const auto owned = !area.object && area.use != Use::archive;
    const auto pa = area.object                ? area.object->frame(offset, true)
                    : area.use == Use::archive ? offset
                                               : allocate();
    if (!pa)
        return 0;
    if (area.bytes.size) {
        const auto begin = max(page, area.data_address);
        const auto end = min(page + page_size, area.data_address + area.bytes.size);
        if (begin < end)
            memcpy(direct(pa) + (begin - page), area.bytes.data + (begin - area.data_address),
                   end - begin);
    }
    if (!pages_.insert(page, pa, area.access, owned)) {
        if (owned)
            release(pa);
        return 0;
    }
    ++counters.demand_faults;
    return pa;
}

u64 Space::physical(u64 va, Access needed) {
    const auto *area = lookup(va);
    if (!area || !allows(area->access, needed))
        return 0;
    const auto page = align_down(va);
    u64 pa = pages_.acquire(page, allows(needed, Access::write), can_allocate());
    if (!pa)
        pa = populate(*area, page);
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
