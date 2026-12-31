#pragma once
#include "word_cache.hpp"
#include "task/thread.hpp"

namespace kernel::sched {
struct Cpu;
class Resume;
[[nodiscard]] Resume handle_word(arch::Frame &frame, Cpu &local);

// There is at most one blocking contender, holding the task ticket. An
// admitted caller can try once. Publication of waiting_ bounds the late
// attempts to one per CPU while the ordered owner waits.
class WordLock final : private ClaimLock {
    u32 waiting_{};

  public:
    constexpr WordLock() : ClaimLock(contention::Group::word) {}

    using ClaimLock::unlock;

    [[nodiscard]] bool try_lock() {
        if (!__atomic_load_n(&waiting_, __ATOMIC_SEQ_CST))
            return ClaimLock::try_lock();
        probe_.missed();
        return false;
    }

    template <class F> void lock(F on_wait) {
        u64 queued = 0;
        if (!claim()) {
            queued = probe_.timestamp();
            __atomic_store_n(&waiting_, 1, __ATOMIC_SEQ_CST);
            do {
                on_wait();
                arch::relax();
            } while (!claim());
            __atomic_store_n(&waiting_, 0, __ATOMIC_RELEASE);
        }
        probe_.acquired(queued);
    }
};

using BucketGuard = HeldLock<WordLock>;

struct alignas(64) WordBucket {
    WordLock lock;
    Waiters waiters;

    // While linked, a node's key, owner and links are protected by the bucket.
    // A matching process scope is also required to publish a wake.
    static Thread *find(Thread *t, const Word &word, const Process &p) {
        for (; t; t = t->links.next)
            if (t->word_pa == word.key() &&
                (word.shared || (t->process == &p && t->word_va == word.va)))
                break;
        return t;
    }

    template <class Protect, class Resume>
    Result<usize> wake(const Word &word, const Process &p, usize limit, Protect protect,
                       Resume resume) {
        auto *first = find(waiters.first, word, p);
        if (!first)
            return 0;
        // Private keys only match the caller. For shared aliases preflight
        // the selected prefix before committing even the first wake.
        if (word.shared) {
            Owners peers{*first->process};
            auto *last = first;
            for (usize n = 1; n < limit; ++n) {
                last = find(last->links.next, word, p);
                if (!last)
                    break;
                peers |= Owners{*last->process};
            }
            if (!protect(peers))
                return std::unexpected(Status::busy);
        }
        usize count = 0;
        for (auto *t = first; t;) {
            // Publication can let the destination reuse the slot immediately.
            auto *next = t->links.next;
            resume(*t);
            if (++count == limit)
                break;
            t = find(next, word, p);
        }
        return count;
    }
};

WordBucket &word_bucket(unsigned index);

// The caller holds ordered control for the selected wait's owner.
// Neighboring nodes can belong to other processes even for private keys.
[[nodiscard]] BucketGuard lock_wait(WaitState::Snapshot wait);
} // namespace kernel::sched
