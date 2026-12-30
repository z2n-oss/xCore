#include "trace.hpp"
#include "vm.hpp"
#include "log.hpp"

namespace kernel::vm {
namespace {
using Regions = Pool<Region>;
usize objects;
} // namespace

RegionRef Region::create(u64 bytes) {
    if (!bytes || bytes > user_end || bytes % page_size)
        return {};
    auto object = Regions::take();
    if (!object)
        return {};
    object->length = bytes;
    __atomic_fetch_add(&objects, 1, __ATOMIC_RELAXED);
    return RegionRef(object.release());
}

usize Region::count() {
    return __atomic_load_n(&objects, __ATOMIC_RELAXED);
}

void Region::retain() {
    if (__atomic_fetch_add(&refs, 1, __ATOMIC_RELAXED) == ~usize{})
        panic("region reference overflow");
}

bool Region::release_ref() {
    const auto before = __atomic_fetch_sub(&refs, 1, __ATOMIC_ACQ_REL);
    if (!before)
        panic("region reference underflow");
    if (before != 1)
        return false;
    __atomic_fetch_sub(&objects, 1, __ATOMIC_RELAXED);
    return true;
}

void Region::drop() {
    if (release_ref())
        Regions::put(this);
}

void RetiredRegions::drop(Region &region) {
    if (region.release_ref()) {
        region.next_ = first_;
        first_ = &region;
    }
}

void RetiredRegions::drain() {
    while (first_) {
        auto *region = first_;
        first_ = region->next_;
        Regions::put(region);
    }
}

u64 Region::frame(u64 offset, bool allow_allocation) {
    trace::record(trace::Op::page, 0, offset / page_size, length / page_size);
    return pages.frame(offset / page_size, length / page_size, allow_allocation);
}
} // namespace kernel::vm
