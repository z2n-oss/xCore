#include "tables.hpp"
#include "arch/x86_64/platform.hpp"
#include "log.hpp"
#include "diag/contention.hpp"
#include <xc/memory.hpp>

namespace kernel::vm {
constinit Counters counters{};

Counters::Events &Counters::local() {
    return per_cpu[arch::cpu()];
}

namespace {
constexpr u64 present = 1, writable = 2, user = 4, private_page = 512;
// No pager or writeback policy consumes A/D yet. Mark present leaves
// accessed, and writable leaves dirty. This keeps the hardware walkers
// from taking exclusive ownership of the same cache line after a shootdown.
constexpr u64 accessed = 1u << 5, dirty = 1u << 6;
constexpr u64 nx = 1ull << 63, address_bits = 0x000ffffffffff000ull;

constexpr u64 attributes(Access access, bool owned, bool write) {
    return user | (owned ? private_page : 0) | (access != Access::none ? present | accessed : 0) |
           (write ? writable | dirty : 0) | (allows(access, Access::execute) ? 0 : nx);
}

u64 leaf(u64 pa, Access access, bool owned) {
    const auto write = allows(access, Access::write) && (!owned || unique(pa));
    return pa | attributes(access, owned, write);
}

void free_tree(u64 pa, unsigned level, FrameBatch &frames) {
    auto *entries = direct<u64>(pa);
    for (usize i = 0; i < (level == 4 ? 256u : 512u); ++i) {
        auto entry = entries[i];
        if (!entry)
            continue;
        if (level > 1)
            free_tree(entry & address_bits, level - 1, frames);
        else if (entry & private_page)
            frames.add(entry & address_bits);
    }
    frames.add(pa);
}
} // namespace

Retirement::Retirement(PageTable &table, u64 base, u64 end, Access access, bool erase)
    : root_(table.residents) {
    table.change(base, end, access, erase, *this);
}

Retirement::~Retirement() {
    if (pending_)
        root_.finish(pending_);
    // The FrameBatch member cannot release the final references until
    // after this destructor body has obtained every acknowledgment.
}

void Retirement::add(u64 pa, bool table) {
    detached_ |= table;
    if (!drained_) {
        if (frames_.try_defer(pa))
            return;
        // No frame has been released yet. The VM lock prevents re-entry
        // from this first overflow through the rest of the walk.
        root_.revoke();
        drained_ = true;
        frames_.spill();
    }
    frames_.add(pa);
}

void Retirement::publish(u64 first, usize pages) {
    // A non-leaf edit also invalidates paging-structure caches.
    if (!drained_)
        pending_ = root_.issue(first, detached_ ? 0 : pages);
}

bool PageTable::create() {
    if (root_)
        return false;
    OwnedFrame root{allocate()};
    if (!root || !residents.request_.prepare(arch::cpu_count()))
        return false;
    root_ = root.release();
    memcpy(direct<u64>(root_) + 256, direct<u64>(kernel_root()) + 256, 2048);
    return true;
}

void PageTable::destroy() {
    residents.request_.reset();
    if (root_) {
        FrameBatch frames;
        free_tree(root_, 4, frames);
    }
    root_ = 0;
}

// In four-level IA-32e paging, bits 52..61 of a non-leaf entry are
// ignored by the processor. Count nonzero children, including protected
// leaves without the present bit. The VM lock serializes these edits.
struct PageTable::Path {
    static constexpr u64 unit = 1ull << 52;
    static constexpr u64 mask = 1023 * unit;
    static_assert(!(mask & (address_bits | nx)));

    u64 *links[3];
    unsigned depth{};

    unsigned occupancy() const { return unsigned((*links[depth - 1] & mask) / unit); }

    void added() const {
        if (!depth)
            return;
        auto &link = *links[depth - 1];
        if ((link & mask) >= 512 * unit)
            panic("page table occupancy overflow");
        link += unit;
    }

    // No incoming link is recorded for the PML4 root itself. A failed
    // construction can leave an empty suffix. Unwind it with removed = 0.
    void prune(unsigned removed, Retirement *retired = nullptr) {
        while (depth) {
            auto &link = *links[--depth];
            if ((link & mask) < removed * unit)
                panic("page table occupancy underflow");
            link -= removed * unit;
            if (link & mask)
                return;
            const auto pa = link & address_bits;
            link = 0;
            if (retired)
                retired->add(pa, true);
            else
                release(pa);
            removed = 1;
        }
    }
};

template <PageTable::Walk mode> u64 *PageTable::walk(u64 va, Path &path, u64 *skip) {
    if constexpr (mode != Walk::lookup)
        path.depth = 0;
    if (va < user_min || va >= user_end || !root_)
        return nullptr;
    auto *page = direct<u64>(root_);
    for (int shift = 39; shift >= 21; shift -= 9) {
        auto &entry = page[(va >> shift) & 511];
        if (!(entry & present)) {
            if constexpr (mode == Walk::install) {
                const auto pa = allocate();
                if (!pa) {
                    residents.revoke();
                    path.prune(0);
                    return nullptr;
                }
                entry = pa | present | writable | user | accessed;
                path.added();
            } else {
                if (skip)
                    *skip = align_up(va + 1, 1ull << shift);
                return nullptr;
            }
        }
        if constexpr (mode != Walk::lookup)
            path.links[path.depth++] = &entry;
        page = direct<u64>(entry & address_bits);
    }
    return &page[(va >> 12) & 511];
}

u64 *PageTable::lookup(u64 va) {
    Path unused;
    return walk<Walk::lookup>(va, unused);
}

bool PageTable::insert(u64 va, u64 pa, Access access, bool owned) {
    Path path;
    auto *entry = walk<Walk::install>(va, path);
    if (!entry || *entry)
        return false;
    *entry = leaf(pa, access, owned);
    path.added();
    return true;
}

// Called only after validating the logical access against the owning area.
// A read-only translation of a writable private area represents COW.
Result<u64> PageTable::acquire(u64 va, bool writing, bool privileged) {
    auto *entry = lookup(va);
    if (!entry || !(*entry & present))
        return std::unexpected(Status::missing);
    auto pa = *entry & address_bits;
    if (writing && !(*entry & writable)) {
        if (!(*entry & private_page))
            return std::unexpected(Status::denied);
        if (!unique(pa)) {
            if (!privileged && under_pressure())
                return std::unexpected(Status::no_memory);
            auto copy = duplicate(pa);
            if (!copy)
                return std::unexpected(Status::no_memory);
            // Retire all old translations before dropping the reference.
            residents.replace(va, *entry, leaf(copy, Access::read_write, true));
            release(pa);
            pa = copy;
            counters.local().cow_copies.add();
        } else {
            *entry |= writable | dirty;
        }
    }
    return pa;
}

// Skip absent subtrees in a sparse range. Prune once per populated leaf
// table, including a partially mapped final table.
template <class F> bool PageTable::visit(u64 base, u64 end, F fn, Retirement *erase) {
    while (base < end) {
        u64 next = end;
        Path path;
        auto *entry = walk<Walk::track>(base, path, &next);
        if (!entry) {
            base = next;
            continue;
        }
        next = min(end, align_up(base + 1, 1ull << 21));
        // The incoming link counts all live leaves, even outside a
        // partial edit. Once we have seen them all the suffix is empty.
        const auto limit = path.occupancy();
        unsigned seen = 0;
        for (; base < next; base += page_size, ++entry) {
            if (!*entry)
                continue;
            if (!fn(base, *entry))
                return false;
            if (++seen == limit)
                break;
        }
        base = next;
        if (erase && seen)
            path.prune(seen, erase);
    }
    return true;
}

void PageTable::change(u64 base, u64 end, Access access, bool erase, Retirement &retired) {
    const auto count = (end - base) / page_size;
    bool changed = false;
    auto edit = [&](u64, u64 &entry) {
        const auto owned = (entry & private_page) != 0;
        const auto pa = entry & address_bits;
        const auto updated = erase ? 0 : leaf(pa, access, owned);
        if (updated == entry)
            return true;
        if (erase && owned)
            retired.add(pa);
        entry = updated;
        changed = true;
        return true;
    };
    visit(base, end, edit, erase ? &retired : nullptr);
    if (changed)
        retired.publish(base, count);
}

PageTable::Sharing::~Sharing() {
    if (limit_)
        source_.residents.invalidate(first_, (limit_ - first_) / page_size);
}

bool PageTable::Sharing::copy(u64 base, u64 end, PageTable &child, u64 destination, Access access) {
#ifdef XCORE_LOCK_PROFILE
    // Observe the walk after taking the VM lock. Fork copies to another root.
    contention::SnapshotProbe probe(&source_ == &child);
#endif
    // The destination can have fewer permissions than the source.
    // All shared leaves begin write-protected, including writable VMAs.
    const auto flags = attributes(access, true, false);
    // Consecutive source leaves often populate the same target table.
    // Keep its path until crossing a 2 MiB boundary, even across holes.
    u64 destination_base{};
    u64 *targets = nullptr;
    Path path;
    return source_.visit(base, end, [&](u64 va, u64 &entry) {
        if (!(entry & private_page))
            panic("private mapping without a frame reference");
        const auto pa = entry & address_bits;
        const auto address = destination + (va - base);
        const auto slot = (address >> 12) & 511;
        const auto table = align_down(address, 1ull << 21);
        if (!targets || table != destination_base) {
            auto *first = child.walk<Walk::install>(address, path);
            if (!first)
                return false;
            targets = first - slot;
            destination_base = table;
        }
        auto *target = targets + slot;
        if (*target)
            panic("overlapping COW ranges");
        retain(pa);
        if (entry & writable) {
            entry &= ~(writable | dirty);
            first_ = min(first_, va);
            limit_ = max(limit_, va + page_size);
        }
        *target = pa | flags;
        path.added();
        return true;
    });
}
} // namespace kernel::vm
