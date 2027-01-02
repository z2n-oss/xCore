#pragma once
#include "identity.hpp"
#include "index/segments.hpp"
#include "sync.hpp"
#include <new>
#include <type_traits>
#include <xc/result.hpp>

namespace kernel {
// A claim acquires the previous generation's final stores. The extension
// list owns transitions through zero. Other claims and returns only touch
// the word, even when a reader started with a stale list head.
class TaskVacancies {
    u64 bits_{};

    u64 load() const { return __atomic_load_n(&bits_, __ATOMIC_RELAXED); }

  public:
    static constexpr unsigned capacity = sizeof(u64) * 8;

    void open(u64 mask) { bits_ = mask; }

    bool empty() const { return !load(); }

    [[nodiscard]] unsigned take(bool keep_last) {
        auto bits = load();
        while (bits && (!keep_last || (bits & (bits - 1))))
            if (__atomic_compare_exchange_n(&bits_, &bits, bits & (bits - 1), false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                return __builtin_ctzll(bits);
        return capacity;
    }

    // Return the previous mask so the owner can detect duplicates.
    [[nodiscard]] u64 give(u64 bit) { return __atomic_fetch_or(&bits_, bit, __ATOMIC_RELEASE); }

    // Zero means the bit was not returned. The caller must link the group
    // under its directory lock if it is still empty on retry.
    [[nodiscard]] u64 give_linked(u64 bit) {
        auto bits = load();
        while (bits)
            if (__atomic_compare_exchange_n(&bits_, &bits, bits | bit, false, __ATOMIC_RELEASE,
                                            __ATOMIC_RELAXED))
                return bits;
        return 0;
    }
};

// The directory owns stable cells until teardown. A vacant bit transfers
// exclusive ownership of the name between writers. Readers need the cell's
// separate publication protocol to borrow its replaceable payload.
template <class Cell, class Backend> class Registry {
    // A vacancy word covers as many cells as fit alongside the header.
    static constexpr usize header =
        align_up(sizeof(TaskVacancies) + sizeof(void *) + sizeof(u32), alignof(Cell));
    static constexpr unsigned width =
        min(TaskVacancies::capacity, (page_size - header) / sizeof(Cell));

    static_assert(width >= 2);

    // A partial last group must exclude every unrepresentable name.
    // Zero in the low word is never a valid identity.
    static constexpr u64 vacancies(u32 base) { return low_bits(min(width, ~u32{} - base)); }

    static_assert(vacancies(~u32{} - 1) == 1 && vacancies(~u32{}) == 0);

    struct Group {
        TaskVacancies vacant;
        Group *next{};
        u32 base{};
        Cell cells[width];

        Cell *claim(bool keep_last) {
            const auto i = vacant.take(keep_last);
            if (i == TaskVacancies::capacity)
                return nullptr;
            auto &cell = cells[i];
            cell.name.value = cell.name.next(base + i);
            return &cell;
        }
    };

    static_assert(sizeof(Group) <= page_size && std::is_trivially_destructible_v<Cell>);
    static constexpr unsigned groups = 1u << (31 - __builtin_clz(page_size / sizeof(Group)));
    static constexpr unsigned extent = width * groups;
    static_assert(groups == 1 || width == TaskVacancies::capacity);

    struct Segment {
        Group blocks[groups];
    };

    UniqueResource<u64, Backend::release> first_;
    index::SegmentTail<Backend, extent> tail_;
    u32 count_{};
    // Only growth and transitions through zero change the extension list.
    // The lock nests only the metadata allocator's leaf frame lock.
    BlockingLock lock_{contention::Group::directory};
    Group *extended_{};

    Group *head() const { return __atomic_load_n(&extended_, __ATOMIC_ACQUIRE); }

    void publish(Group *block) { __atomic_store_n(&extended_, block, __ATOMIC_RELEASE); }

    Group &group(u32 slot) const {
        const auto n = slot / extent;
        const auto pa = n ? tail_.lookup(n) : first_.get();
        return reinterpret_cast<Segment *>(Backend::data(pa))->blocks[slot / width % groups];
    }

    // Prefer the direct page even after a large historical peak.
    Cell *direct() {
        if (__atomic_load_n(&count_, __ATOMIC_ACQUIRE))
            for (auto &block : reinterpret_cast<Segment *>(Backend::data(first_.get()))->blocks)
                if (auto *cell = block.claim(false))
                    return cell;
        return nullptr;
    }

    [[nodiscard]] Result<Cell *> grow() {
        const auto n = count_;
        const auto base = u64(n) * extent;
        if (base >= ~u32{})
            return std::unexpected(Status::limit);
        const auto pa = n ? tail_.append(n) : Backend::allocate();
        if (!pa)
            return std::unexpected(Status::no_memory);
        if (!n)
            first_.reset(pa);
        auto *segment = ::new (Backend::data(pa)) Segment{};
        Group *first{};
        for (unsigned i = groups; i--;) {
            auto &block = segment->blocks[i];
            block.base = u32(base) + i * width;
            block.vacant.open(vacancies(block.base));
            block.next = first;
            first = &block;
        }
        auto *cell = first->claim(false);
        __atomic_store_n(&count_, n + 1, __ATOMIC_RELEASE);
        if (n)
            publish(first);
        return cell;
    }

  public:
    Cell *lookup(u32 index) const {
        if (index == ~u32{} || index / extent >= __atomic_load_n(&count_, __ATOMIC_ACQUIRE))
            return nullptr;
        return &group(index).cells[index % width];
    }

    [[nodiscard]] Result<Cell *> take() {
        if (auto *cell = direct())
            return cell;
        // A stale head remains addressable. Claiming a nonfinal bit
        // never requires following its protected next link.
        if (auto *block = head())
            if (auto *cell = block->claim(true))
                return cell;
        BlockingGuard guard(lock_);
        if (auto *cell = direct())
            return cell;
        auto *block = head();
        if (!block)
            return grow();
        auto *cell = block->claim(false);
        if (block->vacant.empty())
            publish(block->next);
        return cell;
    }

    // The generation survives withdrawal. A slot at its final generation
    // is never linked back into the free list.
    [[nodiscard]] bool give(Cell &cell) {
        if (!cell.name.reusable())
            return true;
        const auto index = cell.name.index();
        auto &block = group(index);
        const auto bit = u64{1} << (index % width);
        if (index < extent)
            return !(block.vacant.give(bit) & bit);
        if (auto previous = block.vacant.give_linked(bit))
            return !(previous & bit);
        BlockingGuard guard(lock_);
        const auto bits = block.vacant.give(bit);
        if (!bits) {
            block.next = head();
            publish(&block);
        }
        return !(bits & bit);
    }
};
} // namespace kernel
