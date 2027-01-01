#pragma once
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <bit>
#include <memory>
#include <new>
#include <utility>

namespace xc {
namespace [[gnu::visibility("hidden")]] crt {
class SmallBlocks;

// Every payload begins immediately after this header. A nonzero length
// describes a direct mapping. Small blocks name their class while in use.
struct alignas(16) Block {
    union {
        SmallBlocks *owner;
        u64 base;
    };

    usize length{};
};

inline constexpr usize minimum_stride = 64;
// A half-page stride leaves just one object after the header. Such an
// allocation already owns a whole page and needs no shared list or lock.
inline constexpr usize maximum_stride = page_size / 4;
inline constexpr unsigned class_count = std::bit_width(maximum_stride / minimum_stride);
static_assert((minimum_stride << (class_count - 1)) == maximum_stride && sizeof(Block) == 16);

constexpr unsigned size_class(usize bytes) {
    return std::bit_width((bytes + sizeof(Block) - 1) / minimum_stride);
}

struct Slab {
    Mapping page;
    Slab *previous{}, *next{};
    const unsigned shift;
    // Each page has at most 64 strides. The header owns stride zero.
    const u64 slots = (~u64{} >> (64 - (page_size >> shift))) & ~u64{1};
    u64 free{slots};

    static_assert(page_size / minimum_stride <= 64 && std::has_single_bit(minimum_stride));

    static Slab *create(unsigned index) {
        auto mapping = Mapping::allocate(1);
        if (!mapping || !*mapping)
            return nullptr;
        return ::new (mapping->data())
            Slab{.page = std::move(*mapping), .shift = std::countr_zero(minimum_stride) + index};
    }

    [[nodiscard]] static Mapping retire(Slab &slab) {
        // The page also stores its own owner. Unmap from the stack.
        auto page = std::move(slab.page);
        std::destroy_at(&slab);
        return page;
    }
};

static_assert(sizeof(Slab) <= minimum_stride);

// The caller excludes concurrent mutations and fork. A full slab remains
// reachable through its live blocks and leaves the allocation list.
class alignas(64) SmallBlocks {
    Slab *partial_{};

    void push(Slab &slab) {
        auto &first = partial_;
        slab.previous = nullptr;
        slab.next = first;
        if (first)
            first->previous = &slab;
        first = &slab;
    }

    void unlink(Slab &slab) {
        if (slab.previous)
            slab.previous->next = slab.next;
        else
            partial_ = slab.next;
        if (slab.next)
            slab.next->previous = slab.previous;
    }

  public:
    Mutex mutex;

    SmallBlocks() = default;
    SmallBlocks(const SmallBlocks &) = delete;
    SmallBlocks &operator=(const SmallBlocks &) = delete;

    [[nodiscard]] void *take(unsigned index) {
        auto *slab = partial_;
        if (!slab) {
            slab = Slab::create(index);
            if (!slab)
                return nullptr;
            push(*slab);
        }
        const auto slot = std::countr_zero(slab->free);
        slab->free &= slab->free - 1;
        if (!slab->free)
            unlink(*slab);
        const auto offset = usize(slot) << slab->shift;
        auto *block = ::new (slab->page.data() + offset) Block{.owner = this};
        return block + 1;
    }

    [[nodiscard]] Mapping put(Block &block) {
        auto &slab = *reinterpret_cast<Slab *>(align_down(detail::address(&block)));
        const auto slot = (detail::address(&block) & (page_size - 1)) >> slab.shift;
        if (!slab.free)
            push(slab);
        slab.free |= u64{1} << slot;
        if (slab.free == slab.slots) {
            unlink(slab);
            return Slab::retire(slab);
        }
        return {};
    }
};
} // namespace crt
} // namespace xc
