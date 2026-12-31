#pragma once
#include "log.hpp"
#include "vm/boot.hpp"
#include <new>

namespace kernel::arch {
// The owning subsystem initializes its permanent array on the BSP before
// releasing the APs. CPU selection and synchronization belong to that
// subsystem. The element type determines alignment and isolation.
template <class T> class PerCpu {
    static_assert(alignof(T) <= xc::page_size);
    T *items_{};
    unsigned count_{};

  public:
    constexpr PerCpu() = default;
    PerCpu(const PerCpu &) = delete;
    PerCpu &operator=(const PerCpu &) = delete;

    void initialize(unsigned count) {
        if (items_ || !count || count > ~xc::usize{} / sizeof(T))
            panic("invalid per-CPU storage");
        auto *memory = vm::boot_storage(sizeof(T) * count);
        if (!memory)
            panic("no memory for per-CPU storage");
        items_ = ::new (memory) T[count]{};
        count_ = count;
    }

    unsigned size() const { return count_; }

    T &operator[](unsigned cpu) { return items_[cpu]; }

    const T &operator[](unsigned cpu) const { return items_[cpu]; }

    T *begin() { return items_; }

    const T *begin() const { return items_; }

    T *end() { return items_ + count_; }

    const T *end() const { return items_ + count_; }
};
} // namespace kernel::arch
