#include "frames.hpp"
#include "metadata.hpp"
#include "log.hpp"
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
constexpr u64 bands_base = refs_base + (1ull << 37);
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

constexpr unsigned shards = min(64, arch::max_cpus);
constinit index::FrameBands<Metadata, shards> available;
usize reserve;
u64 supervisor;

// Consume only the ends of the final ranges. A prefix of the original
// inventory then accounts for all free pages, even across large holes.
// Permanent metadata and its page tables never enter the free lists.
class Bootstrap {
    const boot::Range *ranges_;
    u32 count_;
    u64 cursor_;

    void reset() {
        const auto &tail = ranges_[count_ - 1];
        cursor_ = tail.start + tail.size;
    }

  public:
    Bootstrap(const boot::Range *ranges, u32 count) : ranges_(ranges), count_(count) { reset(); }

    u64 page() {
        if (cursor_ == ranges_[count_ - 1].start) {
            if (!--count_)
                panic("no memory for frame metadata");
            reset();
        }
        cursor_ -= page_size;
        memset(direct(cursor_), 0, page_size);
        return cursor_;
    }

    void map(u64 start, u64 end) {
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
                entry = page() | present | writable | nx;
        }
    }

    void publish() const {
        for (u32 i = 0; i < count_; ++i) {
            const auto &r = ranges_[i];
            const auto end = i + 1 == count_ ? cursor_ : r.start + r.size;
            available.seed(r.start / page_size, end / page_size);
        }
    }
};

FrameReferences &references(u64 pa) {
    if (!pa || pa % page_size || pa >= boot::physical_limit)
        panic("bad frame");
    return *reinterpret_cast<FrameReferences *>(refs_base +
                                                pa / page_size * sizeof(FrameReferences));
}

// During early frame setup GS has no per-CPU base yet. Clear or copy
// only after taking exclusive ownership outside the allocator lock.
u64 obtain() {
    const auto pa = available.take(arch::cpu_count() ? arch::cpu() : 0) * page_size;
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
    const auto *ranges = direct<boot::Range>(info.inventory.start);
    Bootstrap memory(ranges, info.count);
    supervisor = memory.page();
    auto *root = direct<u64>(supervisor);
    memcpy(root + 256, direct<u64>(info.page_table) + 256, 2048);
    if (root[510])
        panic("occupied frame metadata window");
    for (u32 i = 0; i < info.count; ++i) {
        const auto &r = ranges[i];
        const auto first = r.start / page_size, end = (r.start + r.size) / page_size;
        memory.map(refs_base + first * sizeof(FrameReferences),
                   refs_base + end * sizeof(FrameReferences));
        memory.map(bands_base + first, bands_base + end);
    }
    arch::switch_root(supervisor);
    memory.publish();
    reserve = min(free_count() / 32, 1024);
    protect_alias(info.kernel);
    protect_alias(info.archive);
    arch::flush_root();
    log("xCore: free frames=");
    hex(free_count());
    log(" kernel root=");
    hex(supervisor);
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
