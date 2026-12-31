#pragma once
#include "bench/array.hpp"
#include <xc/thread.hpp>

namespace benchmark {
constexpr xc::u32 affinity_words(xc::u32 cpus) {
    return cpus / 64 + (cpus % 64 != 0);
}

// Tests pin a thread and verify both its actual CPU and the entire
// allowed set. A single matching bit does not prove exclusivity.
inline bool pinned(xc::u32 target) {
    const auto cpus = xc::cpu_count();
    if (target >= cpus || xc::cpu() != target)
        return false;
    const auto count = affinity_words(cpus);
    for (xc::u32 i = 0; i < count; ++i) {
        const auto expected = i == target / 64 ? 1ull << (target % 64) : 0;
        if (xc::affinity_word(i) != expected)
            return false;
    }
    return true;
}

// Capture once during setup. Workers only read the saved words.
// Callers own their thread's affinity for the duration of the probe.
class Affinity {
    xc::u32 count_;
    Array<xc::u64> words_;

    explicit Affinity(xc::u32 cpus, bool all) : count_(affinity_words(cpus)), words_(count_) {
        if (!count_ || !words_)
            return;
        xc::u64 any{};
        for (xc::u32 i = 0; i < count_; ++i) {
            words_[i] = all ? ~xc::u64{} : xc::affinity_word(i);
            any |= words_[i];
        }
        if (all && cpus % 64)
            words_[count_ - 1] = (1ull << (cpus % 64)) - 1;
        if (!any)
            count_ = 0;
    }

  public:
    Affinity() : Affinity(xc::cpu_count(), false) {}

    static Affinity all() { return Affinity{xc::cpu_count(), true}; }

    explicit operator bool() const { return count_ && words_; }

    xc::Status apply(xc::u64 id = 0) const {
        return *this ? xc::set_affinity_words(words_.data(), count_, id) : xc::Status::invalid;
    }

    bool current() const {
        if (!*this)
            return false;
        for (xc::u32 i = 0; i < count_; ++i)
            if (xc::affinity_word(i) != words_[i])
                return false;
        return true;
    }
};
} // namespace benchmark
