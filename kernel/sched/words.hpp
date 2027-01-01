#pragma once
#include "word_cache.hpp"
#include "task/thread.hpp"

namespace kernel::sched {
struct Cpu;
class Resume;
[[nodiscard]] Resume handle_word(arch::Frame &frame, Cpu &local);

using BucketGuard = Guard;

struct alignas(64) WordBucket {
    TicketLock lock{contention::Group::word};

  private:
    Waiters waiters_;
    usize count_{};

    // While linked, a node's key, owner and links are protected by the bucket.
    // A matching process scope is also required to publish a wake.
    static Thread *find(Thread *t, const Word &word, const Process &p) {
        for (; t; t = t->links.next)
            if (t->word_pa == word.key() &&
                (word.shared || (t->process == &p && t->word_va == word.va)))
                break;
        return t;
    }

    template <class Visit>
    static usize prefix(Thread *first, const Word &word, const Process &p, usize limit,
                        Visit visit) {
        usize count = 0;
        for (auto *t = first; t;) {
            // Publication can let the destination reuse the slot immediately.
            auto *next = t->links.next;
            if (!visit(*t) || ++count == limit)
                break;
            t = find(next, word, p);
        }
        return count;
    }

  public:
    void push(Thread &thread) {
        waiters_.push(thread);
        ++count_;
    }

    void erase(Thread &thread) {
        waiters_.erase(thread);
        --count_;
    }

    // Participants must preflight the entire shared prefix. A failed
    // extension leaves the original operation safe to retry.
    template <class Protect, class Resume>
    Result<usize> wake(const Word &word, const Process &p, usize limit, Protect protect,
                       Resume resume) {
        auto *first = find(waiters_.first, word, p);
        if (!first)
            return 0;
        if (word.shared) {
            bool ready = true;
            prefix(first, word, p, limit, [&](Thread &t) {
                ready = protect(Owner{*t.process});
                return ready;
            });
            if (!ready)
                return std::unexpected(Status::busy);
        }
        return prefix(first, word, p, limit, [&](Thread &t) {
            resume(t);
            return true;
        });
    }

    // Hold the caller's VM throughout. Each handoff keeps only a stable
    // gate and restarts from the current head after covering both owners.
    template <class Covers, class Acquire, class Resume>
    Result<usize> wake_ordered(const Word &word, const Process &p, usize requested, Covers covers,
                               Acquire acquire, Resume resume) {
        BucketGuard claim(lock);
        const auto limit = min(requested, count_);
        usize handoffs = count_, done = 0;
        while (done < limit) {
            Owner next;
            done += prefix(find(waiters_.first, word, p), word, p, limit - done, [&](Thread &t) {
                const Owner peer{*t.process};
                if (!covers(peer)) {
                    next = peer;
                    return false;
                }
                resume(t);
                return true;
            });
            // Each handoff either covers the selected waiter or finds that
            // it left the FIFO. New arrivals cannot extend either budget.
            if (!next.gate || !handoffs)
                break;
            --handoffs;
            claim.reset();
            if (!acquire(next))
                return std::unexpected(Status::cancelled);
            claim.acquire(lock);
        }
        return done;
    }
};

WordBucket &word_bucket(unsigned index);

// The caller holds exclusive control of the selected wait's owner.
// Neighboring nodes can belong to other processes even for private keys.
[[nodiscard]] BucketGuard lock_wait(WaitState::Snapshot wait);
} // namespace kernel::sched
