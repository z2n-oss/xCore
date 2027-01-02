#include "frames.hpp"
#include "metadata.hpp"
#include "diag/print.hpp"
#include "index/frame_bands.hpp"
#include "arch/x86_64/instructions.hpp"
#include "arch/x86_64/platform.hpp"
#include <xc/memory.hpp>

namespace kernel::vm {
namespace {
constexpr u64 present = 1, writable = 2, large = 128, nx = 1ull << 63;
constexpr u64 address_bits = 0x000ffffffffff000ull;
// PML4 slot 510 is private to the physical allocator. Back only those
// pages touched by a usable range. Sparse holes cost no leaf storage and
// a frame number selects its metadata in constant time on every CPU.
constexpr u64 refs_base = 0xffffff0000000000ull;
constexpr u64 bands_base = refs_base + (1ull << 38);
constexpr usize upper_frame = boot::physical_limit / page_size;
static_assert(boot::direct_base + boot::physical_limit <= refs_base);
static_assert(refs_base + upper_frame * sizeof(FrameReferences) <= bands_base);
static_assert(sizeof(index::FrameBand) == index::FrameBand::width);
static_assert(bands_base + upper_frame <= refs_base + (1ull << 39));

struct Metadata {
    static index::FrameBand &band(u64 number) {
        return *reinterpret_cast<index::FrameBand *>(bands_base +
                                                     number * sizeof(index::FrameBand));
    }
};

constinit index::FrameBands<Metadata> available;
usize reserve;
u64 supervisor;

// The tail of the metadata window belongs to permanent boot objects.
// Start on a fresh PDPT entry so preflight can account exactly for every
// newly required directory and page table. PML4[509] stays independent.
constexpr u64 storage_start = align_up(bands_base + upper_frame, 1ull << 30);
constexpr u64 storage_limit = refs_base + (1ull << 39);
static_assert(storage_start < storage_limit);
constinit u64 cursor = storage_start;

constexpr usize storage_frames(u64 end) {
    const auto pages = (end - storage_start) / page_size;
    const auto tables = (pages + 511) / 512;
    const auto directories = (tables + 511) / 512;
    return pages + tables + directories;
}

static_assert(storage_frames(storage_start) == 0);
static_assert(storage_frames(storage_start + page_size) == 3);
static_assert(storage_frames(storage_start + (1ull << 21)) == 514);
static_assert(storage_frames(storage_start + (1ull << 30) + page_size) == 262660);

template <class Page, class Leaf> void map_pages(u64 start, u64 end, Page page, Leaf leaf) {
    for (u64 va = align_down(start); va < end; va += page_size) {
        auto *table = direct<u64>(supervisor);
        for (unsigned shift = 39; shift > 12; shift -= 9) {
            auto &entry = table[(va >> shift) & 511];
            if (!entry)
                entry = page() | present | writable | nx;
            table = direct<u64>(entry & address_bits);
        }
        auto &entry = table[(va >> 12) & 511];
        if (!entry)
            entry = leaf(va) | present | writable | nx;
    }
}

template <class Page> void map_pages(u64 start, u64 end, Page page) {
    map_pages(start, end, page, [&](u64) { return page(); });
}

// Consume only the ends of the final ranges. A prefix of the original
// inventory then accounts for all free pages, even across large holes.
// Permanent metadata and its page tables never enter the free lists.
class Bootstrap {
    const boot::Range *ranges_{};
    u32 count_{};
    u64 cursor_{};
    usize remaining_{};

    void reset() {
        const auto &tail = ranges_[count_ - 1];
        cursor_ = tail.start + tail.size;
    }

  public:
    constexpr Bootstrap() = default;

    Bootstrap(const boot::Range *ranges, u32 count) : ranges_(ranges), count_(count) {
        for (u32 i = 0; i < count; ++i)
            remaining_ += ranges[i].size / page_size;
        reset();
    }

    bool active() const { return ranges_ != nullptr; }

    usize remaining() const { return remaining_; }

    u64 page() {
        if (cursor_ == ranges_[count_ - 1].start) {
            if (!--count_)
                panic("no memory for frame metadata");
            reset();
        }
        --remaining_;
        cursor_ -= page_size;
        memset(direct(cursor_), 0, page_size);
        return cursor_;
    }

    void publish() const {
        for (u32 i = 0; i < count_; ++i) {
            const auto &r = ranges_[i];
            const auto end = i + 1 == count_ ? cursor_ : r.start + r.size;
            available.seed(r.start / page_size, end / page_size);
        }
    }
};

// The BSP can reserve permanent arrays before the firmware processor
// inventory is known. Only after discovery do free bands acquire owners.
constinit Bootstrap memory;

FrameReferences &references(u64 pa) {
    if (!pa || pa % page_size || pa >= boot::physical_limit)
        panic("bad frame");
    return *reinterpret_cast<FrameReferences *>(refs_base +
                                                pa / page_size * sizeof(FrameReferences));
}

// Regular allocation begins after the BSP has established its GS base.
u64 obtain() {
    const auto pa = available.take(arch::cpu()) * page_size;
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
            const auto page = memory.page();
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
    const auto *ranges = direct<boot::Range>(info.inventory.start);
    memory = Bootstrap(ranges, info.count);
    supervisor = memory.page();
    auto *root = direct<u64>(supervisor);
    memcpy(root + 256, direct<u64>(info.page_table) + 256, 2048);
    if (root[509] || root[510])
        panic("occupied supervisor window");
    const auto next = [] { return memory.page(); };
    for (u32 i = 0; i < info.count; ++i) {
        const auto &r = ranges[i];
        const auto first = r.start / page_size, end = (r.start + r.size) / page_size;
        map_pages(refs_base + first * sizeof(FrameReferences),
                  refs_base + end * sizeof(FrameReferences), next);
        map_pages(bands_base + first, bands_base + end, next);
    }
    arch::switch_root(supervisor);
    protect_alias(info.kernel);
    protect_alias(info.payload);
    arch::flush_root();
}

void initialize_frame_arenas(unsigned count) {
    available.initialize(count);
    memory.publish();
    if (available.size() != memory.remaining())
        panic("inconsistent free frame count");
    memory = {};
    reserve = min(free_count() / 32, 1024);
    XC_LOG(Info, debugcon, "xCore: free frames={:#x} kernel root={:#x}", free_count(), supervisor);
}

u64 kernel_root() {
    return supervisor;
}

void *boot_storage(usize bytes) {
    if (!bytes || bytes > storage_limit - cursor)
        return nullptr;
    const auto start = cursor;
    const auto end = start + align_up(bytes);
    const auto budget = memory.active() ? memory.remaining() : free_count();
    if (storage_frames(end) - storage_frames(start) > budget)
        return nullptr;
    map_pages(start, end, [] {
        if (memory.active())
            return memory.page();
        const auto pa = allocate();
        if (!pa)
            panic("boot storage accounting");
        return pa;
    });
    cursor = end;
    return reinterpret_cast<void *>(start);
}

volatile u8 *map_mmio(const boot::Info &info, boot::Range range) {
    if (!range.valid(u64{1} << 52) || range.start < 0x100000)
        return nullptr;
    const boot::Range protected_ranges[] = {
        info.kernel,
        info.payload,
        info.inventory,
        {info.trampoline, page_size},
        {info.page_table, page_size},
        {info.rsdp, 1},
        {reinterpret_cast<u64>(&info) - boot::direct_base, page_size}};
    for (auto reserved : protected_ranges)
        if (range.overlaps(reserved))
            return nullptr;
    const auto *ram = direct<boot::Range>(info.inventory.start);
    for (u32 i = 0; i < info.count; ++i)
        if (range.overlaps(ram[i]))
            return nullptr;

    constexpr u64 base = refs_base - (u64{1} << 39);
    static_assert(base == boot::direct_base + boot::physical_limit);
    static u64 next = base;
    if (range.size > refs_base - next)
        return nullptr;
    constexpr auto tables = [](u64 bytes) {
        return (bytes > 0) + (align_up(bytes, 1ull << 21) >> 21) +
               (align_up(bytes, 1ull << 30) >> 30);
    };
    const auto before = next - base;
    if (tables(before + range.size) - tables(before) > free_count())
        return nullptr;
    const u64 start = next;
    next += range.size;
    // PWT + PCD selects UC with the architectural reset PAT.
    map_pages(
        start, next,
        [] {
            const auto page = allocate();
            if (!page)
                panic("MMIO page table accounting");
            return page;
        },
        [&](u64 va) { return (range.start + (va - start)) | 0x18; });
    return reinterpret_cast<volatile u8 *>(start);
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
        available.give(pa / page_size);
}

void FrameBatch::flush() {
    if (count_ == 1)
        release(frames_[0]);
    else {
        unsigned returned = 0;
        for (unsigned i = 0; i < count_; ++i)
            if (references(frames_[i]).drop())
                frames_[returned++] = frames_[i] / page_size;
        available.give_many(frames_, returned);
    }
    count_ = 0;
}
} // namespace kernel::vm
