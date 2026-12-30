#include "tables.hpp"
#include "log.hpp"
#include <xc/memory.hpp>

namespace kernel::vm {
Counters counters;

namespace {
constexpr u64 present = 1, writable = 2, user = 4, private_page = 512;
constexpr u64 nx = 1ull << 63, address_bits = 0x000ffffffffff000ull;

u64 leaf(u64 pa, Access access, bool owned) {
    const auto write = allows(access, Access::write) && (!owned || unique(pa));
    return pa | user | (owned ? private_page : 0) | (access != Access::none ? present : 0) |
           (write ? writable : 0) | (allows(access, Access::execute) ? 0 : nx);
}

void free_tree(u64 pa, unsigned level) {
    auto *entries = direct<u64>(pa);
    for (usize i = 0; i < (level == 4 ? 256u : 512u); ++i) {
        auto entry = entries[i];
        if (!entry)
            continue;
        if (level > 1)
            free_tree(entry & address_bits, level - 1);
        else if (entry & private_page)
            release(entry & address_bits);
    }
    release(pa);
}
} // namespace

bool PageTable::create() {
    if (root_)
        return false;
    root_ = allocate();
    if (!root_)
        return false;
    memcpy(direct<u64>(root_) + 256, direct<u64>(kernel_root()) + 256, 2048);
    return true;
}

void PageTable::destroy() {
    if (residents.readers())
        panic("resident page table destroyed");
    if (root_)
        free_tree(root_, 4);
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

    bool last() const { return (*links[depth - 1] & mask) == unit; }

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
    void prune(unsigned removed) {
        while (depth) {
            auto &link = *links[--depth];
            if ((link & mask) < removed * unit)
                panic("page table occupancy underflow");
            link -= removed * unit;
            if (link & mask)
                return;
            const auto pa = link & address_bits;
            link = 0;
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
                entry = pa | present | writable | user;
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

u64 *PageTable::lookup(u64 va, u64 *skip) {
    Path unused;
    return walk<Walk::lookup>(va, unused, skip);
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
u64 PageTable::acquire(u64 va, bool writing, bool allow_allocation) {
    auto *entry = lookup(va);
    if (!entry || !(*entry & present))
        return 0;
    auto pa = *entry & address_bits;
    if (writing && !(*entry & writable)) {
        if (!(*entry & private_page))
            return 0;
        if (!unique(pa)) {
            if (!allow_allocation)
                return 0;
            auto copy = duplicate(pa);
            if (!copy)
                return 0;
            // Retire all old translations before dropping the reference.
            residents.replace(va, *entry, leaf(copy, Access::read_write, true));
            release(pa);
            pa = copy;
            __atomic_fetch_add(&counters.cow_copies, 1, __ATOMIC_RELAXED);
        } else {
            *entry |= writable;
        }
    }
    return pa;
}

// Skip absent subtrees in a sparse range. Prune once per populated leaf
// table, including a partially mapped final table.
template <class F> bool PageTable::visit(u64 base, u64 end, bool erase, F fn) {
    while (base < end) {
        u64 next = end;
        Path path;
        auto *entry = erase ? walk<Walk::erase>(base, path, &next) : lookup(base, &next);
        if (!entry) {
            base = next;
            continue;
        }
        next = min(end, align_up(base + 1, 1ull << 21));
        unsigned removed = 0;
        for (; base < next; base += page_size, ++entry) {
            if (!*entry)
                continue;
            if (!fn(base, *entry))
                return false;
            ++removed;
        }
        if (erase && removed)
            path.prune(removed);
    }
    return true;
}

void PageTable::change(u64 base, u64 end, Access access, bool erase) {
    if (erase && end - base == page_size) {
        Path path;
        auto *entry = walk<Walk::erase>(base, path);
        if (!entry || !*entry)
            return;
        const auto previous = *entry;
        // Keep the root when the table survives. Revoking the last
        // translation must also retire all cached ancestors before reuse.
        if (path.last()) {
            residents.revoke();
            *entry = 0;
        } else {
            residents.replace(base, *entry, 0);
        }
        if (previous & private_page)
            release(previous & address_bits);
        path.prune(1);
        return;
    }
    if (!erase && end - base == page_size) {
        auto *entry = lookup(base);
        if (entry && *entry)
            residents.replace(base, *entry,
                              leaf(*entry & address_bits, access, *entry & private_page));
        return;
    }
    residents.revoke();
    visit(base, end, erase, [&](u64, u64 &entry) {
        const auto owned = (entry & private_page) != 0;
        const auto pa = entry & address_bits;
        if (erase && owned)
            release(pa);
        entry = erase ? 0 : leaf(pa, access, owned);
        return true;
    });
}

bool PageTable::share(u64 base, u64 end, PageTable &child, u64 destination) {
    // Count actual overlapping page-table walks, after synchronization.
    // A same-space share is a snapshot. A different destination is a fork.
    const bool snapshot = this == &child;
    if (snapshot) {
        const auto active = __atomic_add_fetch(&counters.active_snapshots, 1, __ATOMIC_RELAXED);
        __atomic_fetch_max(&counters.snapshot_peak, active, __ATOMIC_RELAXED);
    }
    ScopeExit done{[&] {
        if (snapshot)
            __atomic_fetch_sub(&counters.active_snapshots, 1, __ATOMIC_RELAXED);
    }};
    // Consecutive source leaves often populate the same target table.
    // Keep its path until crossing a 2 MiB boundary, even across holes.
    u64 destination_base{};
    u64 *targets = nullptr;
    Path path;
    return visit(base, end, false, [&](u64 va, u64 &entry) {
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
        entry &= ~writable;
        *target = entry;
        path.added();
        return true;
    });
}
} // namespace kernel::vm
