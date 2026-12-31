#pragma once
#include <xc/base.hpp>
#include <new>

namespace benchmark {
// A column locates its elements from its own address. A forked process
// can use either mapping of a shared table without following pointers
// into the other alias.
template <class T> struct Column {
    xc::usize offset{};

    T *data() { return reinterpret_cast<T *>(reinterpret_cast<xc::usize>(this) + offset); }

    const T *data() const {
        return reinterpret_cast<const T *>(reinterpret_cast<xc::usize>(this) + offset);
    }

    T &operator[](xc::usize i) { return data()[i]; }

    const T &operator[](xc::usize i) const { return data()[i]; }
};

// Reserve aligned columns after the fixed header before requesting any
// pages. Bind them once in the completed mapping, before launching peers.
class Layout {
    xc::usize bytes_;

    template <class T> struct Block {
        xc::usize start, count;

        void bind(void *header, Column<T> &column) const {
            const auto storage = reinterpret_cast<xc::usize>(header) + start;
            column.offset = storage - reinterpret_cast<xc::usize>(&column);
            if (count)
                ::new (reinterpret_cast<void *>(storage)) T[count]{};
        }
    };

  public:
    explicit Layout(xc::usize header) : bytes_(header) {}

    template <class T> [[nodiscard]] Block<T> reserve(xc::usize count) {
        static_assert(__is_trivially_destructible(T) && alignof(T) <= xc::page_size);
        constexpr auto alignment = xc::max(64, alignof(T));
        const auto start = xc::align_up(bytes_, alignment);
        if (!bytes_ || start < bytes_ || count > (~xc::usize{} - start) / sizeof(T)) {
            bytes_ = 0;
            return {};
        }
        bytes_ = start + count * sizeof(T);
        return {start, count};
    }

    xc::usize pages() const { return xc::align_up(bytes_) / xc::page_size; }
};
} // namespace benchmark
