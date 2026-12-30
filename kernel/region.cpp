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
    if (offset >= length)
        return 0;
    const auto index = offset / page_size;
    const auto capacity = length / page_size;
    // A split can rewrite sparse nodes in place. Publish the last
    // successful page and frame number together for same-page followers.
    constexpr u64 frames = boot::physical_limit / page_size;
    static_assert(user_end / page_size <= ~u64{} / frames);
    const bool cache = pages.sparse(capacity);
    const auto probe = [&]() -> u64 {
        if (!cache)
            return pages.lookup(index, capacity);
        const auto word = __atomic_load_n(&recent_, __ATOMIC_ACQUIRE);
        return word / frames == index ? word % frames * page_size : 0;
    };
    if (const auto pa = probe())
        return pa;
    // The winner of a concurrent first fault usually publishes our page
    // after zeroing its private suffix. Bound the retries before queueing.
    constexpr unsigned rechecks = 32;
    for (unsigned i = 0; i < rechecks && lock.busy(); ++i) {
        arch::relax();
        if (const auto pa = probe())
            return pa;
    }
    BlockingGuard guard(lock);
    const auto pa = pages.frame(index, capacity, allow_allocation);
    if (cache && pa && pa < boot::physical_limit)
        __atomic_store_n(&recent_, index * frames + pa / page_size, __ATOMIC_RELEASE);
    return pa;
}
} // namespace kernel::vm
