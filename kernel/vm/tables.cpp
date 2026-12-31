#include "tables.hpp"
#include "arch/x86_64/platform.hpp"
#include "log.hpp"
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

u64 leaf(u64 pa, Access access, bool owned) {
    const auto write = allows(access, Access::write) && (!owned || unique(pa));
    return pa | user | (owned ? private_page : 0) |
           (access != Access::none ? present | accessed : 0) | (write ? writable | dirty : 0) |
           (allows(access, Access::execute) ? 0 : nx);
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

Retirement::~Retirement() {
    if (pending_)
        pending_->finish();
    // The FrameBatch member cannot release the final references until
    // after this destructor body has obtained every acknowledgment.
}

void Retirement::drain(Residency &residents) {
    residents.revoke();
    drained_ = true;
}

void Retirement::add(u64 pa, bool table) {
    detached_ |= table;
    if (drained_)
        frames_.add(pa);
    else
        frames_.defer(pa);
}

void Retirement::publish(Residency &residents, u64 first, usize pages) {
    // Clearing a non-leaf can also invalidate paging-structure caches for
    // adjacent addresses. In that case reload the whole root on each CPU.
    if (residents.issue(first, detached_ ? 0 : pages))
        pending_ = &residents;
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
template <class F> bool PageTable::visit(u64 base, u64 end, bool erase, F fn, Retirement *retired) {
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
            path.prune(removed, retired);
    }
    return true;
}

void PageTable::change(u64 base, u64 end, Access access, bool erase, Retirement &retired) {
    const auto count = (end - base) / page_size;
    // Long unmaps instead drain residency once. This bounds temporary
    // storage and avoids sending a train of IPIs for a sparse range.
    const bool drain = erase && count > Retirement::max_leaves;
    bool changed = false;
    auto edit = [&](u64, u64 &entry) {
        const auto owned = (entry & private_page) != 0;
        const auto pa = entry & address_bits;
        const auto updated = erase ? 0 : leaf(pa, access, owned);
        if (updated == entry)
            return true;
        // An untouched reservation has no translation to evict. Drain
        // once before modifying or freeing the first actual leaf.
        if (drain && !changed)
            retired.drain(residents);
        if (erase && owned)
            retired.add(pa);
        entry = updated;
        changed = true;
        return true;
    };
    if (count == 1) {
        Path path;
        auto *entry = erase ? walk<Walk::erase>(base, path) : lookup(base);
        if (!entry || !*entry)
            return;
        edit(base, *entry);
        if (erase)
            path.prune(1, &retired);
    } else {
        visit(base, end, erase, edit, &retired);
    }
    if (changed && !drain)
        retired.publish(residents, base, count);
}

PageTable::Sharing::~Sharing() {
    if (limit_ && source_.residents.issue(first_, (limit_ - first_) / page_size))
        source_.residents.finish();
}

bool PageTable::Sharing::copy(u64 base, u64 end, PageTable &child, u64 destination) {
    // Count actual overlapping page-table walks, after synchronization.
    // A same-space share is a snapshot. A different destination is a fork.
    const bool snapshot =
        &source_ == &child &&
        __atomic_load_n(&counters.snapshot_peak, __ATOMIC_RELAXED) < arch::cpu_count();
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
    return source_.visit(base, end, false, [&](u64 va, u64 &entry) {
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
        *target = entry;
        path.added();
        return true;
    });
}
} // namespace kernel::vm
