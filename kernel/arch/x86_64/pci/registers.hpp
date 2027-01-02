#pragma once
#include <xc/base.hpp>

namespace kernel::arch::pci {
using namespace xc;

class Registers {
    volatile u8 *base_{};

  public:
    constexpr Registers() = default;

    constexpr explicit Registers(volatile u8 *base) : base_(base) {}

    explicit operator bool() const { return base_ != nullptr; }

    template <class T> T read(usize offset) const {
        return *reinterpret_cast<volatile T *>(base_ + offset);
    }

    template <class T> void write(usize offset, T value) const {
        *reinterpret_cast<volatile T *>(base_ + offset) = value;
    }

    Registers at(usize offset) const { return Registers{base_ + offset}; }
};
} // namespace kernel::arch::pci
