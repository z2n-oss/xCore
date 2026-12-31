#pragma once
#include <xc/heap.hpp>
#include <new>

namespace benchmark {
// Allocate and initialize once at setup. Keep addresses stable until
// every producer has stopped, including automatic joins on failure.
template <class T, xc::usize Alignment = alignof(T)> class Array {
    static_assert(Alignment >= alignof(T) && !(Alignment & (Alignment - 1)));
    T *data_{};
    xc::usize count_;

  public:
    explicit Array(xc::usize count) : count_(count) {
        if (!count || count > ~xc::usize{} / sizeof(T))
            return;
        if (auto *storage = xc::allocate_bytes(count * sizeof(T), Alignment))
            data_ = ::new (storage) T[count]{};
    }

    Array(const Array &) = delete;
    Array &operator=(const Array &) = delete;

    ~Array() {
        if (!data_)
            return;
        for (auto i = count_; i; --i)
            data_[i - 1].~T();
        xc::free_bytes(data_);
    }

    explicit operator bool() const { return !count_ || data_; }

    T *data() { return data_; }

    const T *data() const { return data_; }

    T *begin() { return data_; }

    T *end() { return data_ ? data_ + count_ : nullptr; }

    T &operator[](xc::usize i) { return data_[i]; }

    const T &operator[](xc::usize i) const { return data_[i]; }
};
} // namespace benchmark
