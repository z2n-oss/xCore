#pragma once
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <bit>
#include <new>
#include <utility>

namespace xc {
namespace [[gnu::visibility("hidden")]] crt {
struct Slab;

// Every payload begins immediately after this header. A nonzero length
// describes a direct mapping. Small blocks name their slab while in use.
struct alignas(16) Block {
    union {
        Slab *owner;
        Block *next;
        u64 base;
    };

    usize length{};
};

inline constexpr usize minimum_stride = 64;
inline constexpr unsigned class_count = 6;
inline constexpr usize maximum_stride = minimum_stride << (class_count - 1);
static_assert(maximum_stride == page_size / 2 && sizeof(Block) == 16);

constexpr unsigned size_class(usize bytes) {
    return std::bit_width((bytes + sizeof(Block) - 1) / minimum_stride);
}

struct Slab {
    Mapping page;
    Slab *previous{}, *next{};
    Block *free{};
    u32 used{}, index;

    static Slab *create(unsigned index) {
        auto mapping = Mapping::allocate(1);
        if (!mapping || !*mapping)
            return nullptr;
        auto *slab = ::new (mapping->data()) Slab{.page = std::move(*mapping), .index = index};
        const auto size = minimum_stride << index;
        for (usize offset = size; offset < page_size; offset += size)
            slab->free = ::new (slab->page.data() + offset) Block{.next = slab->free};
        return slab;
    }

    static void retire(Slab &slab) {
        // The page also stores its own owner. Unmap from the stack.
        auto page = std::move(slab.page);
        slab.~Slab();
    }
};

static_assert(sizeof(Slab) <= minimum_stride);

// The caller excludes concurrent mutations and fork. A full slab remains
// reachable through its live blocks and leaves the allocation list.
class SmallBlocks {
    Slab *partial_[class_count]{};

    void push(Slab &slab) {
        auto &first = partial_[slab.index];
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
            partial_[slab.index] = slab.next;
        if (slab.next)
            slab.next->previous = slab.previous;
    }

  public:
    SmallBlocks() = default;
    SmallBlocks(const SmallBlocks &) = delete;
    SmallBlocks &operator=(const SmallBlocks &) = delete;

    [[nodiscard]] void *take(unsigned index) {
        auto *slab = partial_[index];
        if (!slab) {
            slab = Slab::create(index);
            if (!slab)
                return nullptr;
            push(*slab);
        }
        auto *block = slab->free;
        slab->free = block->next;
        if (!slab->free)
            unlink(*slab);
        ++slab->used;
        block->owner = slab;
        return block + 1;
    }

    void put(Block &block) {
        auto &slab = *block.owner;
        if (!--slab.used) {
            if (slab.free)
                unlink(slab);
            Slab::retire(slab);
            return;
        }
        if (!slab.free)
            push(slab);
        block.next = slab.free;
        slab.free = &block;
    }
};
} // namespace crt
} // namespace xc
