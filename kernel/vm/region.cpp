#include "diag/trace.hpp"
#include "vm.hpp"
#include "log.hpp"

namespace kernel::vm {
namespace {
using Regions = Pool<Region>;

// The last reference can leave on any CPU, even outside admission.
// Debit the original arena to keep independent samples nonnegative.
struct alignas(64) LiveRegions {
    usize count;
};

constinit arch::PerCpu<LiveRegions> objects;
} // namespace

void Region::initialize(unsigned count) {
    objects.initialize(count);
    Regions::initialize(count);
}

RegionRef Region::create(u64 bytes) {
    if (!bytes || bytes > user_end || bytes % page_size)
        return {};
    auto object = Regions::take();
    if (!object)
        return {};
    object->length = bytes;
    object->refs = 1;
    __atomic_fetch_add(&objects[Regions::owner(object.get())].count, 1, __ATOMIC_RELAXED);
    return RegionRef::adopt(object.release());
}

usize Region::count() {
    usize total = 0;
    for (const auto &arena : objects)
        total += __atomic_load_n(&arena.count, __ATOMIC_RELAXED);
    return total;
}

void Region::retain(usize count) {
    const auto before = __atomic_fetch_add(&refs, count, __ATOMIC_RELAXED);
    if (!before || before > ~usize{} - count)
        panic("region reference overflow");
}

bool Region::release_ref() {
    // A retain borrows a live reference. As the sole owner we can
    // release without a locked decrement, just as for physical frames.
    if (__atomic_load_n(&refs, __ATOMIC_ACQUIRE) == 1) {
        __atomic_store_n(&refs, 0, __ATOMIC_RELAXED);
    } else {
        const auto before = __atomic_fetch_sub(&refs, 1, __ATOMIC_ACQ_REL);
        if (!before)
            panic("region reference underflow");
        if (before != 1)
            return false;
    }
    __atomic_fetch_sub(&objects[Regions::owner(this)].count, 1, __ATOMIC_RELAXED);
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
    // A service may use the emergency reserve to reattach old state.
    // Client-driven growth of its backing is ordinary data allocation.
    if (exclusive)
        return pages.exclusive().frame(offset / page_size, length / page_size,
                                       allow_allocation && !under_pressure());
    return pages.frame(offset / page_size, length / page_size, allow_allocation);
}
} // namespace kernel::vm
