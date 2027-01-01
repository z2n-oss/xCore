#pragma once
#include "task/process.hpp"

namespace kernel::sched {
// An address belongs to the caller's VM. Private waits follow the VA
// through COW. Shared aliases name a region and a byte offset.
struct Word {
    u64 va{}, pa{};
    vm::Region *region{};
    u64 offset{};

    WordDirectory &directory(Process &p) const { return region ? region->waits : p.waits; }

    u64 key() const { return region ? offset : va; }

    u8 lane() const { return WordDirectory::lane(key()); }

    static Result<Word> resolve(Process &process, u64 va, bool waiting) {
        auto &space = process.space;
        const auto *area = space.lookup(va);
        if (!area || !allows(area->access, Access::read))
            return std::unexpected(Status::fault);
        auto *region = area->object.get();
        // Waking private waiters does not fault in untouched pages.
        if (!waiting && !region)
            return Word{va};
        const auto pa = space.physical(va);
        if (!pa)
            return std::unexpected(Status::fault);
        return Word{va, pa, region, area->offset + (va - area->begin)};
    }

    bool matches(u32 expected) const {
        return __atomic_load_n(vm::direct<u32>(pa), __ATOMIC_ACQUIRE) == expected;
    }
};

// Entries are hints, never pins. A hit is usable only inside a single
// nonblocking operation while this CPU is a resident of the caller's
// root. Recheck after every point that may service a TLB request. The VM
// writer cannot retire the page until all such readers acknowledge or leave.
class WordCache {
    struct Entry {
        u64 page, frame, revision;
        u64 pid;
        vm::Region *region;
        u64 offset;
    };

    static constexpr unsigned size = 4;
    Entry entries_[size]{};

    static unsigned slot(u64 va) { return va / page_size % size; }

  public:
    Word lookup(Process &p, u64 address) const {
        const auto &e = entries_[slot(address)];
        if (e.pid != p.id || e.page != align_down(address) || e.revision == ~u64{} ||
            e.revision != p.space.residents().revision())
            return {};
        const auto displacement = address - e.page;
        return {address, e.frame + displacement, e.region, e.offset + displacement};
    }

    // Called under the address-space guard. Never cache a hole or a
    // private wake that did not actually translate the page.
    void remember(Process &p, const Word &word) {
        if (word.pa)
            entries_[slot(word.va)] = {
                align_down(word.va), align_down(word.pa),    p.space.residents().revision(), p.id,
                word.region,         align_down(word.offset)};
    }
};
} // namespace kernel::sched
