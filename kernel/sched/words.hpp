#pragma once
#include "word_cache.hpp"

namespace kernel::sched {
struct Cpu;
class Resume;
[[nodiscard]] Resume handle_word(arch::Frame &frame, Cpu &local);

// A waiter may mark the word between the two attempts. It can never
// replace the identity while it is still owned by the exiting thread.
inline void release_owner(u64 &word, u64 id) {
    auto observed = abi::exit_owner(id);
    if (!__atomic_compare_exchange_n(&word, &observed, 0, false, __ATOMIC_RELEASE,
                                     __ATOMIC_RELAXED) &&
        observed == (abi::exit_owner(id) | abi::owner_waiters))
        (void)__atomic_compare_exchange_n(&word, &observed, 0, false, __ATOMIC_RELEASE,
                                          __ATOMIC_RELAXED);
}

// Called under the VM lock or after all assignments have left a stopped
// address space. Both keep the mapping live through ordered wake.
void release_on_exit(Thread &thread, TaskGuard &state);

// A wake holds either the calling VM or its resident translation. A
// timeout or stop has no such mapping. Retain the region until after
// unlocking, even if detaching the last waiter lets an unmapper proceed.
class [[nodiscard]] WaitGuard {
    vm::RegionRef pin_;
    Guard lock_;

  public:
    WaitGuard() = default;

    // Under the process writer private queues are already exclusive.
    explicit WaitGuard(Thread &t) {
        const auto wait = t.phase.read();
        if (wait.shared) {
            pin_ = vm::RegionRef(t.word_region);
            lock_.acquire(pin_->waits.lookup(wait.lane)->lock);
        }
    }

    // Holding the route excludes removal of a live shared wait.
    // Private wakeups can still win before the lane is locked.
    bool try_acquire(Thread &t, WaitState::Snapshot wait) {
        if (wait.shared) {
            pin_ = vm::RegionRef(t.word_region);
            return lock_.try_acquire(pin_->waits.lookup(wait.lane)->lock);
        }
        return lock_.try_acquire(t.process->waits.lookup(wait.lane)->lock);
    }
};

// Area references cover aliases even after an unmap removes the range.
void cancel_mappings(Process &process, u64 base, u64 bytes, const vm::Area *first);

// No process acquisition can block while the domain is held. An
// unsuccessful try leaves the entire prefix in place. An ordered wake
// can commit a covered prefix and then acquire a different pair.
class WordWake {
    WordDomain &domain_;
    u64 key_;
    bool shared_;

    struct Prefix {
        Thread *first{}, *last{};
        Owner missing{};
        usize size{};
    };

    Prefix select(usize limit, u64 cutoff, auto &covers) const {
        Prefix prefix;
        auto *item = domain_.queues.find(key_);
        prefix.first = item;
        Owner previous;
        while (item) {
            if (shared_) {
                if (item->word_order > cutoff)
                    break;
                Owner peer{*item->process};
                if (peer != previous && !covers(peer)) {
                    prefix.missing = peer;
                    break;
                }
                previous = peer;
            }
            prefix.last = item;
            if (++prefix.size == limit || item->links.next == prefix.first)
                break;
            item = item->links.next;
        }
        return prefix;
    }

    void deliver(Prefix prefix, auto &resume) {
        if (prefix.size)
            domain_.queues.consume(*prefix.first, *prefix.last, resume);
    }

  public:
    WordWake(WordDomain &domain, const Word &word)
        : domain_(domain), key_(word.key()), shared_(word.region != nullptr) {}

    Result<usize> attempt(usize requested, auto protect, auto resume) {
        const auto prefix = select(requested, ~u64{}, protect);
        if (prefix.missing.gate)
            return std::unexpected(Status::busy);
        deliver(prefix, resume);
        return prefix.size;
    }

    Result<usize> ordered(usize requested, auto covers, auto acquire, auto resume) {
        Guard claim(domain_.lock);
        // A newer registration cannot prolong this call, even when a
        // disappearing thread reuses the same cell and the same address.
        const u64 cutoff = domain_.issued;
        usize done = 0;
        while (done < requested) {
            auto prefix = select(requested - done, cutoff, covers);
            deliver(prefix, resume);
            done += prefix.size;
            if (!prefix.missing.gate)
                break;
            claim.reset();
            if (!acquire(prefix.missing))
                return std::unexpected(Status::cancelled);
            claim.acquire(domain_.lock);
        }
        return done;
    }
};
} // namespace kernel::sched
