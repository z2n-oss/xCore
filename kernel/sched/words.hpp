#pragma once
#include "task/process.hpp"
#include "task/thread.hpp"

namespace kernel {
// An address belongs to the caller's VM. Private waits follow the VA
// through COW. Shared aliases use the stable physical word as their key.
struct Word {
    static constexpr unsigned hash_bits = 7, buckets = 1u << hash_bits;
    u64 va{}, pa{};
    bool shared{};

    static Result<Word> resolve(Process &process, u64 va, bool waiting) {
        auto &space = process.space;
        const auto *area = space.lookup(va);
        if (!area || !allows(area->access, Access::read))
            return std::unexpected(Status::fault);
        const bool shared = bool(area->object);
        // Waking private waiters does not fault in untouched pages.
        if (!waiting && !shared)
            return Word{va};
        const auto pa = space.physical(va);
        if (!pa)
            return std::unexpected(Status::fault);
        return Word{va, pa, shared};
    }

    u64 key() const { return shared ? pa : 0; }

    bool matches(u32 expected) const {
        return __atomic_load_n(vm::direct<u32>(pa), __ATOMIC_ACQUIRE) == expected;
    }

    unsigned bucket(const Process &process) const {
        const u64 identity = shared ? pa : va ^ (u64(process.id) << 32);
        return (identity * 0x9e3779b97f4a7c15ull) >> (64 - hash_bits);
    }

    bool accepts(const Thread &t, const Process &p) const {
        return t.word_pa == key() && (shared || (t.process == &p && t.word_va == va));
    }
};

// Entries are hints, never pins. A hit is usable only inside a single
// nonblocking operation while this CPU is a resident of the caller's
// root. Recheck after every point that may service a TLB request. The VM
// writer cannot retire the page until all such readers acknowledge or leave.
class WordCache {
    struct Entry {
        u64 page, frame, revision;
        u32 pid;
        bool shared;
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
        return {address, e.frame + (address - e.page), e.shared};
    }

    // Called under the address-space guard. Never cache a hole or a
    // private wake that did not actually translate the page.
    void remember(Process &p, const Word &word) {
        if (word.pa)
            entries_[slot(word.va)] = {align_down(word.va), align_down(word.pa),
                                       p.space.residents().revision(), p.id, word.shared};
    }
};

struct alignas(64) WordBucket {
    ClaimLock lock{contention::Group::word};
    Waiters waiters;

    template <class F> usize wake(const Word &word, const Process &p, usize limit, F resume) {
        usize count = 0;
        for (auto *t = waiters.first; t;) {
            // Publication can let the destination reuse its links immediately.
            auto *next = t->links.next;
            if (word.accepts(*t, p)) {
                resume(*t);
                if (++count == limit)
                    break;
            }
            t = next;
        }
        return count;
    }
};
} // namespace kernel
