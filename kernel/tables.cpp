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
    root_ = allocate();
    if (!root_)
        return false;
    memcpy(direct<u64>(root_) + 256, direct<u64>(kernel_root()) + 256, 2048);
    return true;
}

void PageTable::destroy() {
    if (root_)
        free_tree(root_, 4);
    root_ = 0;
}

u64 *PageTable::walk(u64 va, bool create, u64 *skip) {
    if (va < user_min || va >= user_end || !root_)
        return nullptr;
    auto *page = direct<u64>(root_);
    for (int shift = 39; shift >= 21; shift -= 9) {
        auto &entry = page[(va >> shift) & 511];
        if (!(entry & present)) {
            if (!create) {
                if (skip)
                    *skip = align_up(va + 1, 1ull << shift);
                return nullptr;
            }
            auto p = allocate();
            if (!p)
                return nullptr;
            entry = p | present | writable | user;
        }
        page = direct<u64>(entry & address_bits);
    }
    return &page[(va >> 12) & 511];
}

void PageTable::prune(u64 va) {
    auto *table = direct<u64>(root_);
    u64 *parents[3];
    unsigned depth = 0;
    for (int shift = 39; shift >= 21; shift -= 9) {
        auto &entry = table[(va >> shift) & 511];
        if (!(entry & present))
            break;
        parents[depth++] = &entry;
        table = direct<u64>(entry & address_bits);
    }
    while (depth) {
        auto &entry = *parents[--depth];
        const u64 pa = entry & address_bits;
        auto *page = direct<u64>(pa);
        for (usize i = 0; i < 512; ++i)
            if (page[i])
                return;
        entry = 0;
        release(pa);
    }
}

bool PageTable::insert(u64 va, u64 pa, Access access, bool owned) {
    auto *entry = walk(va, true);
    if (!entry) {
        synchronize(root_);
        prune(va);
        return false;
    }
    if (*entry)
        return false;
    *entry = leaf(pa, access, owned);
    return true;
}

// Called only after validating the logical access against the owning area.
// A read-only translation of a writable private area represents COW.
u64 PageTable::acquire(u64 va, bool writing, bool allow_allocation) {
    auto *entry = walk(va, false);
    if (!entry || !(*entry & present))
        return 0;
    auto pa = *entry & address_bits;
    if (writing && !(*entry & writable)) {
        if (!(*entry & private_page))
            return 0;
        if (!unique(pa)) {
            if (!allow_allocation)
                return 0;
            auto copy = allocate();
            if (!copy)
                return 0;
            memcpy(direct(copy), direct(pa), page_size);
            // Retire the old translation on every processor before substituting
            // another frame at this virtual address.
            synchronize(root_);
            *entry = leaf(copy, Access::read_write, true);
            release(pa);
            pa = copy;
            ++counters.cow_copies;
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
        auto *entry = walk(base, false, &next);
        if (!entry) {
            base = next;
            continue;
        }
        next = min(end, align_up(base + 1, 1ull << 21));
        const auto start = base;
        for (; base < next; base += page_size, ++entry)
            if (*entry && !fn(base, *entry))
                return false;
        if (erase)
            prune(start);
    }
    return true;
}

void PageTable::change(u64 base, u64 end, Access access, bool erase) {
    synchronize(root_);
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
    return visit(base, end, false, [&](u64 va, u64 &entry) {
        if (!(entry & private_page))
            panic("private mapping without a frame reference");
        const auto pa = entry & address_bits;
        auto *target = child.walk(destination + (va - base), true);
        if (!target) {
            child.prune(destination + (va - base));
            return false;
        }
        if (*target)
            panic("overlapping COW ranges");
        retain(pa);
        entry &= ~writable;
        *target = entry;
        return true;
    });
}
} // namespace kernel::vm
