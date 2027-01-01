#pragma once
#include "index/slots.hpp"
#include "sync.hpp"

namespace bench {
using namespace xc;

// Exactly one execution context owns each CPU's cache at a time. The
// calling CPU and preferred arena can differ. Only an owner can rotate its
// hot word. Remote releases and steals hold that arena's lock, so they
// never race a rotation. The bits themselves are shared atomically.
template <unsigned Frames, unsigned Arenas, unsigned Band, unsigned Batch = 64>
class CachedFrameMap {
    static_assert(Frames && Arenas && Band && Frames % (Arenas * Band) == 0);
    static_assert(Batch == 32 || Batch == 64);
    using Word = std::conditional_t<Batch == 64, u64, u32>;
    static constexpr unsigned capacity = Frames / Arenas;
    static constexpr unsigned words = (capacity - 1) / Batch + 1;

    static constexpr Word bit(unsigned i) { return Word(1) << (i % Batch); }

    struct alignas(64) Arena {
        kernel::BlockingLock lock{kernel::contention::Group::frames};
        unsigned current{};
        Word hot{};
        // Low 32 bits count the cold slots. An odd generation means a
        // batch is moving between the two stores. Neither transfer nor
        // taking a pressure sample needs a global counter or lock.
        static constexpr u64 moving = 1ull << 32;
        u64 state{};
        kernel::Slots<words, false> nonempty;
        Word cold[words]{};

        u64 read_state() const { return __atomic_load_n(&state, __ATOMIC_ACQUIRE); }

        void publish(u64 next) { __atomic_store_n(&state, next, __ATOMIC_RELEASE); }

        Word cached() const { return __atomic_load_n(&hot, __ATOMIC_ACQUIRE); }

        unsigned size() const {
            for (;;) {
                const auto before = read_state();
                const auto bits = cached();
                if (!(before & moving) && before == read_state())
                    return unsigned(before) + __builtin_popcountll(bits);
                kernel::arch::relax();
            }
        }

        // Transfer an entire word while the owner holds its arena lock.
        // The cold array never contains any bits from the active word.
        void rotate(unsigned word, Word bits) {
            const auto previous = cached();
            if (previous) {
                cold[current] = previous;
                nonempty.give(current);
            }
            const auto prior = read_state();
            const auto next =
                prior + __builtin_popcountll(previous) - __builtin_popcountll(cold[word]);
            if (cold[word]) {
                nonempty.erase(word);
                cold[word] = 0;
            }
            publish(prior + moving);
            current = word;
            __atomic_store_n(&hot, bits, __ATOMIC_RELEASE);
            publish(next + 2 * moving);
        }

        bool insert(Word mask) { return !(__atomic_fetch_or(&hot, mask, __ATOMIC_ACQ_REL) & mask); }

        bool give(unsigned index, bool owner) {
            const auto word = index / Batch;
            const auto mask = bit(index);
            if (owner && word == current)
                return insert(mask);
            kernel::BlockingGuard guard(lock);
            if (word == current)
                return insert(mask);
            if (cold[word] & mask)
                return false;
            // Keep a partial cache warm across isolated off-word returns.
            // Sequential releases fill a complete batch per lock visit.
            if (owner && (!cached() || cached() == ~Word{})) {
                rotate(word, cold[word] | mask);
                return true;
            }
            if (!cold[word])
                nonempty.give(word);
            cold[word] |= mask;
            publish(read_state() + 1);
            return true;
        }

        unsigned claim() {
            auto bits = cached();
            while (bits) {
                const Word next = bits & (bits - 1);
                if (__atomic_compare_exchange_n(&hot, &bits, next, false, __ATOMIC_ACQ_REL,
                                                __ATOMIC_ACQUIRE))
                    return current * Batch + unsigned(__builtin_ctzll(bits));
            }
            return capacity;
        }

        unsigned take(bool owner) {
            if (owner) {
                auto index = claim();
                if (index != capacity)
                    return index;
            } else if (!size()) {
                return capacity;
            }
            kernel::BlockingGuard guard(lock);
            // A remote return could have refilled the owner's hot word
            // while it was waiting for the lock. A visitor consumes cold
            // bits first, then borrows even the last cached frame.
            const auto word = nonempty.first();
            if (word == words || (owner && cached()))
                return claim();
            const auto bits = cold[word];
            const Word next = bits & (bits - 1);
            if (owner) {
                rotate(word, next);
            } else {
                cold[word] = next;
                if (!next)
                    nonempty.erase(word);
                publish(read_state() - 1);
            }
            return word * Batch + unsigned(__builtin_ctzll(bits));
        }
    };

    Arena arenas_[Arenas]{};

  public:
    // Before a CPU identity is available, use the locked return path.
    [[nodiscard]] bool give(unsigned frame, unsigned cpu = Arenas) {
        if (frame >= Frames)
            return false;
        const auto home = frame / Band % Arenas;
        const auto index = frame / (Band * Arenas) * Band + frame % Band;
        return arenas_[home].give(index, home == cpu);
    }

    [[nodiscard]] unsigned take(unsigned cpu, unsigned preferred) {
        for (unsigned i = 0; i < Arenas; ++i) {
            const auto home = (preferred + i) % Arenas;
            const auto index = arenas_[home].take(home == cpu);
            if (index != capacity)
                return (index / Band * Arenas + home) * Band + index % Band;
        }
        return Frames;
    }

    [[nodiscard]] unsigned take(unsigned cpu) { return take(cpu, cpu); }

    usize size() const {
        usize total = 0;
        for (const auto &arena : arenas_)
            total += arena.size();
        return total;
    }

    bool under_pressure(unsigned cpu, usize reserve) const {
        return arenas_[cpu].size() <= reserve && size() <= reserve;
    }
};
} // namespace bench
