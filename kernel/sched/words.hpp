#pragma once
#include "word_cache.hpp"
#include "task/thread.hpp"

namespace kernel::sched {
struct alignas(64) WordBucket {
    ClaimLock lock{contention::Group::word};
    Waiters waiters;

    static bool matches(const Word &word, const Thread &t, const Process &p) {
        return t.word_pa == word.key() &&
               (word.shared || (t.process == &p && t.word_va == word.va));
    }

    template <class F> usize wake(const Word &word, const Process &p, usize limit, F resume) {
        usize count = 0;
        for (auto *t = waiters.first; t;) {
            // Publication can let the destination reuse its links immediately.
            auto *next = t->links.next;
            if (matches(word, *t, p)) {
                resume(*t);
                if (++count == limit)
                    break;
            }
            t = next;
        }
        return count;
    }
};

extern WordBucket words[Word::buckets];
} // namespace kernel::sched
