#pragma once
#include "cpu_words.hpp"

namespace kernel::vm {
// The VM lock serializes writers and entry. Exit follows the CR3 switch
// and can race a writer. A CPU cannot leave in the middle of service().
class Shootdown {
    static_assert(__atomic_always_lock_free(sizeof(u64), nullptr));
    static constexpr unsigned width = 64;

    struct Word {
        u64 active{}, targets{};

        u64 readers() const { return __atomic_load_n(&active, __ATOMIC_ACQUIRE); }

        u64 pending() const { return __atomic_load_n(&targets, __ATOMIC_ACQUIRE); }
    };

    CpuWords<Word> words_;
    u64 range_{};

    static u64 bit(unsigned cpu) { return u64{1} << (cpu % width); }

    static u64 local_bit(unsigned cpu, unsigned base) { return cpu - base < width ? bit(cpu) : 0; }

    Word &word(unsigned cpu) { return words_[cpu / width]; }

    template <class Visit> void each(this auto &self, Visit visit) {
        const auto n = self.words_.size();
        for (unsigned i = 0; i < n; ++i)
            visit(self.words_[i], i * width);
    }

  public:
    static void initialize(unsigned cpus) { CpuWords<Word>::initialize(cpus); }

    bool prepare(unsigned cpus) { return words_.prepare(cpus); }

    void reset() {
        each([](const Word &word, unsigned) {
            if (word.readers() || word.pending())
                panic("busy page table destroyed");
        });
        words_.reset();
    }

    void enter(unsigned cpu) { __atomic_fetch_or(&word(cpu).active, bit(cpu), __ATOMIC_RELEASE); }

    void leave(unsigned cpu) { __atomic_fetch_and(&word(cpu).active, ~bit(cpu), __ATOMIC_RELEASE); }

    bool readers(unsigned except = ~0u) const {
        bool active = false;
        each([&](const Word &word, unsigned base) {
            active |= (word.readers() & ~local_bit(except, base)) != 0;
        });
        return active;
    }

    struct Issued {
        unsigned targets{}, ipis{};
        bool local{};
    };

    // Write the range once before publishing any target. Each service
    // must acquire its own bit before reading the shared metadata.
    template <class Send>
    [[nodiscard]] Issued publish(unsigned cpu, u64 first, usize pages, Send send) {
        Issued issued;
        each([&](Word &word, unsigned base) {
            const auto mask = word.readers();
            if (!mask)
                return;
            const auto local = local_bit(cpu, base);
            issued.local |= (mask & local) != 0;
            const auto targets = mask & ~local;
            if (!targets)
                return;
            if (!issued.targets)
                range_ = first | (pages < page_size ? pages : 0);
            __atomic_store_n(&word.targets, targets, __ATOMIC_RELEASE);
            issued.targets += __builtin_popcountll(targets);
            issued.ipis += send(targets, base);
        });
        return issued;
    }

    template <class F> bool service(unsigned cpu, F invalidate) {
        auto &current = word(cpu);
        const auto flag = bit(cpu);
        if (!(current.pending() & flag))
            return false;
        const auto range = range_;
        invalidate(align_down(range), unsigned(range & (page_size - 1)));
        // Clearing the bit is the last access to this batch. A delayed
        // interrupt can only service the current root's current request.
        __atomic_fetch_and(&current.targets, ~flag, __ATOMIC_RELEASE);
        return true;
    }

    template <class Pause> unsigned finish(Pause pause) {
        unsigned departed = 0;
        each([&](Word &word, unsigned) {
            while (const auto pending = word.pending()) {
                if (pending & word.readers()) {
                    pause();
                    continue;
                }
                // Observing a departure also acquires any preceding ack.
                // Read again so it cannot be charged twice.
                departed += __builtin_popcountll(word.pending());
                __atomic_store_n(&word.targets, 0, __ATOMIC_RELEASE);
                break;
            }
        });
        return departed;
    }

    template <class Send> unsigned evict(Send send) const {
        unsigned targets = 0;
        each([&](const Word &word, unsigned base) {
            if (const auto active = word.readers()) {
                targets += __builtin_popcountll(active);
                send(active, base);
            }
        });
        return targets;
    }
};
} // namespace kernel::vm
