#pragma once
#include "identity.hpp"
#include "index/segments.hpp"
#include "index/vacancies.hpp"
#include <new>
#include <type_traits>
#include <xc/result.hpp>

namespace kernel {
// One ordered writer. Readers can always resolve an old slot to its
// stable cell. Only the cell's publication protocol grants access to
// the replaceable payload. No payload is allocated by this directory.
template <class Cell, class Backend> class Registry {
    static constexpr unsigned width = 64;

    struct Group {
        Slots<width> vacant;
        Group *next{};
        u32 base{};
        Cell cells[width];
    };

    static_assert(sizeof(Group) <= page_size && std::is_trivially_destructible_v<Cell>);
    static constexpr unsigned groups = 1u << (31 - __builtin_clz(page_size / sizeof(Group)));
    static constexpr unsigned extent = width * groups;
    static_assert((extent & (extent - 1)) == 0);

    struct Segment {
        Group blocks[groups];
    };

    UniqueResource<u64, Backend::release> first_;
    index::SegmentTail<Backend, extent> tail_;
    // Prefer the directly addressed segment. Reaching a previous peak
    // should not force new work to traverse the deepest occupied tier.
    index::Vacancies<Group, width> direct_, extended_;
    u32 count_{};

    Group &group(u32 slot) const {
        const auto n = slot / extent;
        const auto pa = n ? tail_.lookup(n) : first_.get();
        return reinterpret_cast<Segment *>(Backend::data(pa))->blocks[slot / width % groups];
    }

    [[nodiscard]] Status grow() {
        const auto n = count_;
        const auto base = u64(n) * extent;
        if (base >= ~u32{})
            return Status::limit;
        const auto pa = n ? tail_.append(n) : Backend::allocate();
        if (!pa)
            return Status::no_memory;
        if (!n)
            first_.reset(pa);
        auto *segment = ::new (Backend::data(pa)) Segment{};
        for (unsigned i = groups; i--;) {
            auto &block = segment->blocks[i];
            block.base = u32(base) + i * width;
            // Zero in the low word is never a valid identity.
            if (block.base == ~u32{} - (width - 1))
                block.vacant.erase(width - 1);
            (n ? extended_ : direct_).insert(block);
        }
        __atomic_store_n(&count_, n + 1, __ATOMIC_RELEASE);
        return Status::ok;
    }

  public:
    Cell *lookup(u32 index) const {
        if (index == ~u32{} || index / extent >= __atomic_load_n(&count_, __ATOMIC_ACQUIRE))
            return nullptr;
        return &group(index).cells[index % width];
    }

    [[nodiscard]] Result<Cell *> take() {
        // On an empty directory grow the direct segment. Once it fills,
        // only the extension can add a new page.
        auto &source = direct_.first() || !count_ ? direct_ : extended_;
        if (!source.first()) {
            if (auto result = grow(); result != Status::ok)
                return std::unexpected(result);
        }
        auto &block = *source.first();
        const auto i = source.take(block);
        auto &cell = block.cells[i];
        cell.name.value = cell.name.next(block.base + i);
        return &cell;
    }

    // The generation survives withdrawal. A slot at its final generation
    // is never linked back into the free list.
    [[nodiscard]] bool give(Cell &cell) {
        const auto index = cell.name.index();
        return !cell.name.reusable() ||
               (index < extent ? direct_ : extended_).give(group(index), index % width);
    }
};
} // namespace kernel
