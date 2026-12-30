#include "frames.hpp"
#include "log.hpp"
#include <xc/memory.hpp>

namespace kernel::vm {
namespace {
constexpr u64 present = 1, writable = 2, large = 128, nx = 1ull << 63;
constexpr u64 address_bits = 0x000ffffffffff000ull;
constexpr usize frame_capacity = boot::physical_limit / page_size;
constexpr usize words = frame_capacity / 64;
constexpr usize counts_per_page = page_size / sizeof(u32);

u64 available[words];
u32 *counts[frame_capacity / counts_per_page];
usize first_word, free_pages, reserve;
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
    const auto index = pa / page_size;
    auto &word = available[index / 64];
    const auto bit = 1ull << (index % 64);
    if (word & bit)
        panic("double frame release");
    word |= bit;
    first_word = min(first_word, index / 64);
    ++free_pages;
}

u64 take_frame() {
    if (!free_pages)
        return 0;
    while (first_word < words && !available[first_word])
        ++first_word;
    if (first_word == words)
        panic("frame accounting");
    auto &word = available[first_word];
    const auto pa = (first_word * 64 + __builtin_ctzll(word)) * page_size;
    word &= word - 1;
    --free_pages;
    memset(direct(pa), 0, page_size);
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
    first_word = words;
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
            counts[j] = direct<u32>(pa);
        }
    }
    reserve = min(free_pages / 32, 1024);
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
    return free_pages;
}

bool under_pressure() {
    return free_pages <= reserve;
}

u64 allocate() {
    const auto pa = take_frame();
    if (pa)
        references(pa) = 1;
    return pa;
}

void retain(u64 pa) {
    auto &count = references(pa);
    if (!count || count == ~u32{})
        panic("frame reference overflow");
    ++count;
}

bool unique(u64 pa) {
    return references(pa) == 1;
}

void release(u64 pa) {
    auto &count = references(pa);
    if (!count)
        panic("frame reference underflow");
    if (!--count)
        make_free(pa);
}
} // namespace kernel::vm
