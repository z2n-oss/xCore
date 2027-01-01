#pragma once
#include <xc/base.hpp>

namespace kernel {
// One writer with interrupts masked. Other CPUs may sample the value.
// The owner never needs an atomic read-modify-write.
class LocalCount {
    xc::u64 value_{};

  public:
    xc::u64 read() const { return __atomic_load_n(&value_, __ATOMIC_ACQUIRE); }

    void add(xc::u64 n = 1) { __atomic_store_n(&value_, read() + n, __ATOMIC_RELEASE); }
};

// A remote completion is ordered after publication of the corresponding
// addition. Acquire all removals before sampling any additions. Work in
// progress can inflate a balance, but a sampled debit always has a credit.
class LocalBalance {
    LocalCount added_, removed_;

  public:
    void credit(xc::u64 n = 1) { added_.add(n); }

    void debit(xc::u64 n = 1) { removed_.add(n); }

    template <class Rows, class T> static xc::u64 sample(const Rows &rows, LocalBalance T::*field) {
        xc::u64 total = 0;
        for (const auto &row : rows)
            total -= (row.*field).removed_.read();
        for (const auto &row : rows)
            total += (row.*field).added_.read();
        return total;
    }
};
} // namespace kernel
