#pragma once
#include "vm/boot.hpp"
#include "log.hpp"
#include <new>

namespace kernel::sched {
// Only the issuing CPU modifies its row. Coalesce a destination until
// returning from the trap. Visiting only touched words also bounds an
// empty flush to a single owner-local load.
class WakeTargets {
    struct Word {
        xc::u64 targets{};
        Word *next{};
    };

    Word *words_{};
    Word *head_{};

  public:
    static void initialize(unsigned cpus, auto select) {
        constexpr auto line = 64 / sizeof(Word);
        const auto stride = xc::align_up((xc::usize(cpus) + 63) / 64, line);
        if (!cpus || stride > ~xc::usize{} / sizeof(Word) / cpus)
            panic("invalid wake target size");
        auto *memory = vm::boot_storage(stride * sizeof(Word) * cpus);
        if (!memory)
            panic("cannot allocate wake targets");
        auto *words = ::new (memory) Word[stride * cpus]{};
        for (unsigned i = 0; i < cpus; ++i)
            select(i).words_ = words + i * stride;
    }

    void add(unsigned target) {
        auto &word = words_[target / 64];
        if (!word.targets) {
            word.next = head_;
            head_ = &word;
        }
        word.targets |= xc::u64{1} << (target % 64);
    }

    void flush(auto send) {
        while (head_) {
            auto *word = head_;
            head_ = word->next;
            const auto set = word->targets;
            word->targets = 0;
            send(set, unsigned(word - words_) * 64);
        }
    }
};
} // namespace kernel::sched
