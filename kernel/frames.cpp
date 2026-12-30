#include "frames.hpp"
#include "log.hpp"
#include "slots.hpp"
#include <xc/memory.hpp>

namespace kernel::vm {
namespace {
constexpr u64 present = 1, writable = 2, large = 128, nx = 1ull << 63;
constexpr u64 address_bits = 0x000ffffffffff000ull;
constexpr usize frame_capacity = boot::physical_limit / page_size;
constexpr usize counts_per_page = page_size / sizeof(u32);

constinit Slots<frame_capacity, false> available;
alignas(64) TicketLock frame_lock;
u32 *counts[frame_capacity / counts_per_page];
usize free_pages, reserve;
u64 supervisor;

u32 &references(u64 pa) {
    if (!pa || pa % page_size || pa >= boot::physical_limit)
        panic("bad frame");
    const auto index = pa / page_size;
    if (!counts[index / counts_per_page])
        panic("unmanaged frame");
    return counts[index / counts_per_page][index % counts_per_page];
}

void make_free(u64 pa) {
    if (!available.give(pa / page_size))
        panic("double frame release");
    __atomic_store_n(&free_pages, free_count() + 1, __ATOMIC_RELAXED);
}

// Keep clearing and copying a page out of the allocator critical section.
// The caller owns the frame exclusively once it leaves the bitmap.
u64 take_frame() {
    Guard guard(frame_lock);
    const auto index = available.take();
    if (index == frame_capacity)
        return 0;
    __atomic_store_n(&free_pages, free_count() - 1, __ATOMIC_RELAXED);
    return u64(index) * page_size;
}

u64 obtain() {
    const auto pa = take_frame();
    if (pa)
        __atomic_store_n(&references(pa), 1, __ATOMIC_RELAXED);
    return pa;
}

void protect_alias(const boot::Range range) {
    auto *level = direct<u64>(supervisor);
    for (u64 pa = range.start; pa < range.start + range.size; pa += page_size) {
        u64 va = boot::direct_base + pa;
        auto *pdpt = direct<u64>(level[(va >> 39) & 511] & address_bits);
        auto *pd = direct<u64>(pdpt[(va >> 30) & 511] & address_bits);
        auto &entry = pd[(va >> 21) & 511];
        if (entry & large) {
            auto page = allocate();
            if (!page)
                panic("cannot split kernel mapping");
            auto *pt = direct<u64>(page);
            auto start = align_down(pa, 2 << 20);
            for (usize i = 0; i < 512; ++i)
                pt[i] = (start + i * page_size) | present | writable | nx;
            entry = page | present | writable;
        }
        direct<u64>(entry & address_bits)[(va >> 12) & 511] &= ~writable;
    }
}
} // namespace

void initialize(const boot::Info &info) {
    for (u32 i = 0; i < info.count; ++i) {
        const auto &r = info.usable[i];
        for (u64 pa = r.start; pa < r.start + r.size; pa += page_size)
            make_free(pa);
    }
    // Allocate count pages only for populated stretches of physical RAM.
    for (u32 i = 0; i < info.count; ++i) {
        const auto &r = info.usable[i];
        const auto last = (r.start + r.size - 1) / page_size / counts_per_page;
        for (usize j = r.start / page_size / counts_per_page; j <= last; ++j) {
            if (counts[j])
                continue;
            const auto pa = take_frame();
            if (!pa)
                panic("no memory for frame reference counts");
            memset(direct(pa), 0, page_size);
            counts[j] = direct<u32>(pa);
        }
    }
    reserve = min(free_count() / 32, 1024);
    supervisor = allocate();
    if (!supervisor)
        panic("no memory for kernel root");
    memcpy(direct<u64>(supervisor) + 256, direct<u64>(info.page_table) + 256, 2048);
    protect_alias(info.kernel);
    protect_alias(info.archive);
    log("xCore: free frames=");
    hex(free_count());
    log("\n");
}

u64 kernel_root() {
    return supervisor;
}

usize free_count() {
    return __atomic_load_n(&free_pages, __ATOMIC_RELAXED);
}

bool under_pressure() {
    return free_count() <= reserve;
}

u64 allocate() {
    const auto pa = obtain();
    if (pa)
        memset(direct(pa), 0, page_size);
    return pa;
}

u64 duplicate(u64 source) {
    const auto pa = obtain();
    if (pa)
        memcpy(direct(pa), direct(source), page_size);
    return pa;
}

void retain(u64 pa) {
    const auto before = __atomic_fetch_add(&references(pa), 1, __ATOMIC_RELAXED);
    if (!before || before == ~u32{})
        panic("frame reference overflow");
}

bool unique(u64 pa) {
    return __atomic_load_n(&references(pa), __ATOMIC_ACQUIRE) == 1;
}

void release(u64 pa) {
    const auto before = __atomic_fetch_sub(&references(pa), 1, __ATOMIC_ACQ_REL);
    if (!before)
        panic("frame reference underflow");
    if (before == 1) {
        Guard guard(frame_lock);
        make_free(pa);
    }
}
} // namespace kernel::vm
