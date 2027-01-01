#pragma once
#include "vm/cpu_words.hpp"
#include <xc/result.hpp>

namespace kernel {
using namespace xc;

// The running CPU can replace its own mask under a local process pin.
// A remote change takes process control. A pinned thread can sample one
// word without either. Recheck any unlocked scan before assignment.
class Affinity {
    using Words = vm::CpuWords<u64>;
    Words words_;

    static constexpr u64 online(unsigned cpus, unsigned index) {
        const auto first = usize{index} * 64;
        return first < cpus ? low_bits(cpus - first) : 0;
    }

    static u64 read(const u64 &word) { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); }

    template <class Next> void replace(Next next) {
        const auto n = words_.size();
        for (unsigned i = 0; i < n; ++i) {
            auto &word = words_[i];
            const auto value = next(i);
            if (word != value)
                __atomic_store_n(&word, value, __ATOMIC_RELEASE);
        }
    }

  public:
    static constexpr unsigned none = ~0u;

    static constexpr unsigned count(unsigned cpus) { return Words::count(cpus); }

    static void initialize(unsigned cpus) { Words::initialize(cpus); }

    [[nodiscard]] bool prepare(unsigned cpus) { return words_.prepare(cpus); }

    static constexpr bool valid(unsigned cpus, u64 index, u64 mask) {
        return index < count(cpus) && mask && !(mask & ~online(cpus, unsigned(index)));
    }

    void allow_all(unsigned cpus) {
        replace([=](unsigned index) { return online(cpus, index); });
    }

    void select(unsigned index, u64 mask) {
        replace([=](unsigned i) { return i == index ? mask : 0; });
    }

    void inherit(const Affinity &source) {
        replace([&](unsigned index) { return source.words_[index]; });
    }

    // A draft is invisible until every user word has been copied and
    // validated. Failure drops its segments without touching a live set.
    [[nodiscard]] Status stage(unsigned cpus, u64 length, auto fetch) {
        if (!cpus || length != count(cpus))
            return Status::invalid;
        if (!prepare(cpus))
            return Status::no_memory;
        u64 any = 0;
        for (unsigned index = 0; index < length; ++index) {
            auto &word = words_[index];
            if (!fetch(index, word))
                return Status::fault;
            if (word & ~online(cpus, index))
                return Status::invalid;
            any |= word;
        }
        return any ? Status::ok : Status::invalid;
    }

    u64 word(unsigned index) const { return read(words_[index]); }

    bool contains(unsigned cpu) const { return word(cpu / 64) & (u64{1} << (cpu % 64)); }

    unsigned first_if(auto accept) const {
        const auto n = words_.size();
        for (unsigned i = 0; i < n; ++i) {
            for (auto bits = word(i); bits; bits &= bits - 1) {
                const auto cpu = i * 64 + __builtin_ctzll(bits);
                if (accept(cpu))
                    return cpu;
            }
        }
        return none;
    }

    unsigned only() const {
        unsigned single = none;
        const auto n = words_.size();
        for (unsigned i = 0; i < n; ++i) {
            const auto bits = word(i);
            if (!bits)
                continue;
            if (single != none || (bits & (bits - 1)))
                return none;
            single = i * 64 + __builtin_ctzll(bits);
        }
        return single;
    }

    unsigned first() const {
        return first_if([](unsigned) { return true; });
    }
};
} // namespace kernel
