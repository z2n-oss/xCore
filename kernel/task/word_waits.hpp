#pragma once
#include "index/list.hpp"
#include <xc/base.hpp>

namespace kernel {
struct Thread;

// One cancellation index per address space. The matching word bucket
// already serializes changes to its chain. Distinct buckets can change
// concurrently. Only their empty/nonempty transitions update the summary.
template <class T> class WordChains {
  public:
    static constexpr unsigned hash_bits = 7;
    static constexpr unsigned buckets = 1u << hash_bits;

  private:
    T *heads_[buckets]{};
    xc::u64 active_[buckets / 64]{};

  public:
    void insert(unsigned bucket, T &thread) {
        auto &head = heads_[bucket];
        thread.word_links = {nullptr, head};
        if (head)
            head->word_links.previous = &thread;
        else
            __atomic_fetch_or(&active_[bucket / 64], 1ull << (bucket % 64), __ATOMIC_RELEASE);
        head = &thread;
    }

    void erase(unsigned bucket, T &thread) {
        auto &head = heads_[bucket];
        auto [previous, next] = thread.word_links;
        (previous ? previous->word_links.next : head) = next;
        if (next)
            next->word_links.previous = previous;
        if (!head)
            __atomic_fetch_and(&active_[bucket / 64], ~(1ull << (bucket % 64)), __ATOMIC_RELEASE);
        thread.word_links = {};
    }

    bool pending() const {
        for (const auto &word : active_)
            if (__atomic_load_n(&word, __ATOMIC_ACQUIRE))
                return true;
        return false;
    }

    // Ordered coverage of this process excludes mutations to its own
    // links. The callback may remove the current node with the bucket held.
    template <class F> void each(F visit) const {
        unsigned base = 0;
        for (const auto &word : active_) {
            for (auto bits = __atomic_load_n(&word, __ATOMIC_ACQUIRE); bits; bits &= bits - 1) {
                auto *item = heads_[base + unsigned(__builtin_ctzll(bits))];
                while (item) {
                    auto *next = item->word_links.next;
                    visit(*item);
                    item = next;
                }
            }
            base += 64;
        }
    }
};

using WordWaits = WordChains<Thread>;
} // namespace kernel
