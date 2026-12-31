#include "frames.hpp"
#include "metadata.hpp"
#include "log.hpp"
#include "index/frames.hpp"
#include "arch/x86_64/platform.hpp"
#include <xc/memory.hpp>

namespace kernel::vm {
namespace {
constexpr u64 present = 1, writable = 2, large = 128, nx = 1ull << 63;
constexpr u64 address_bits = 0x000ffffffffff000ull;
constexpr usize frame_capacity = boot::physical_limit / page_size;
constexpr usize counts_per_page = page_size / sizeof(FrameReferences);

constinit index::FrameMap<frame_capacity, arch::max_cpus, 64> available;
FrameReferences *counts[frame_capacity / counts_per_page];
usize reserve;
u64 supervisor;

FrameReferences &references(u64 pa) {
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
}

// Keep clearing and copying a page out of the allocator critical section.
// The caller owns the frame exclusively once it leaves the bitmap.
u64 take_frame() {
    // During early frame setup GS has no per-CPU base yet.
    const auto index = available.take(arch::cpu_count() ? arch::cpu() : 0);
    if (index == frame_capacity)
        return 0;
    return u64(index) * page_size;
}

u64 obtain() {
    const auto pa = take_frame();
    if (pa)
        references(pa).open();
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
            counts[j] = direct<FrameReferences>(pa);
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
    return available.size();
}

bool under_pressure() {
    return available.under_pressure(arch::cpu(), reserve);
}

u64 allocate() {
    const auto pa = obtain();
    if (pa)
        memset(direct(pa), 0, page_size);
    return pa;
}

u64 metadata_frame() {
    return allocate();
}

void release_metadata(u64 pa) {
    release(pa);
}

u64 duplicate(u64 source) {
    const auto pa = obtain();
    if (pa)
        memcpy(direct(pa), direct(source), page_size);
    return pa;
}

void retain(u64 pa) {
    references(pa).retain();
}

bool unique(u64 pa) {
    return references(pa).unique();
}

void release(u64 pa) {
    if (references(pa).drop())
        make_free(pa);
}

void FrameBatch::flush() {
    if (count_ == 1)
        release(frames_[0]);
    else {
        unsigned returned = 0;
        for (unsigned i = 0; i < count_; ++i)
            if (references(frames_[i]).drop())
                frames_[returned++] = frames_[i] / page_size;
        if (!available.give_many(frames_, returned))
            panic("duplicate frame in batch");
    }
    count_ = 0;
}
} // namespace kernel::vm
