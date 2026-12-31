#pragma once
#include <xc/base.hpp>

namespace kernel {
// One writer with interrupts masked. Other CPUs may sample the value.
// The owner never needs an atomic read-modify-write.
class LocalCount {
    xc::u64 value_{};

  public:
    xc::u64 read() const { return __atomic_load_n(&value_, __ATOMIC_RELAXED); }

    void add(xc::u64 n = 1) { __atomic_store_n(&value_, read() + n, __ATOMIC_RELAXED); }
};
} // namespace kernel
