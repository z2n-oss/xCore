#pragma once
#include <xc/base.hpp>

namespace kernel::index {
// The scheduler owns synchronization and passes stable slot numbers. A
// restricted thread is linked into each eligible CPU's FIFO. A thread
// eligible everywhere needs one link in a shared FIFO. Comparing the two
// heads by age preserves oldest-eligible dispatch.
template <unsigned N, unsigned Cpus, bool Shared = true> class ReadyLanes {
    static_assert(N && N <= 255 && Cpus && Cpus <= 8);
    using Id = xc::u8;

    struct Lane {
        struct Link {
            Id previous, next;
        };

        // ID zero is the sentinel. The same splice handles the only
        // entry, either end and removal from the middle.
        Link links[N + 1]{};
        Id size{};

        Id front() const { return links[0].next; }

        void append(Id id) {
            auto &tail = links[0].previous;
            links[id] = {tail, 0};
            links[tail].next = id;
            tail = id;
            ++size;
        }

        void unlink(Id id) {
            const auto [previous, next] = links[id];
            links[previous].next = next;
            links[next].previous = previous;
            --size;
        }
    };

    Lane lanes_[Cpus + Shared]{};
    xc::u8 masks_[N + 1]{};
    xc::u64 order_[Shared ? N + 1 : 1]{};
    Id size_{};
    unsigned all_ = (1u << Cpus) - 1;

    template <class F> void for_lanes(unsigned mask, F visit) {
        if constexpr (Shared) {
            if (mask == all_)
                return visit(lanes_[Cpus]);
        }
        for (unsigned bits = mask; bits; bits &= bits - 1)
            visit(lanes_[__builtin_ctz(bits)]);
    }

    void unlink(Id id) {
        for_lanes(masks_[id], [id](Lane &lane) { lane.unlink(id); });
        masks_[id] = 0;
        --size_;
    }

  public:
    // The set of online CPUs is fixed at boot.
    void configure(unsigned cpus) {
        if (!cpus || cpus > Cpus || size_)
            __builtin_trap();
        all_ = (1u << cpus) - 1;
    }

    unsigned online_mask() const { return all_; }

    unsigned count() const { return size_; }

    bool contains(unsigned slot) const { return masks_[slot + 1]; }

    unsigned eligible(unsigned cpu) const {
        if constexpr (Shared)
            return lanes_[cpu].size + lanes_[Cpus].size;
        return lanes_[cpu].size;
    }

    void erase(unsigned slot) {
        if (contains(slot))
            unlink(slot + 1);
    }

    void push(unsigned slot, xc::u64 mask) {
        if (slot >= N || !mask || mask > all_)
            __builtin_trap();
        const Id id = slot + 1;
        if (masks_[id])
            unlink(id);
        masks_[id] = mask;
        ++size_;
        if constexpr (Shared)
            order_[id] = ++order_[0];
        for_lanes(mask, [id](Lane &lane) { lane.append(id); });
    }

    [[nodiscard]] unsigned take(unsigned cpu) {
        const auto local = lanes_[cpu].front();
        if constexpr (Shared) {
            auto &lane = lanes_[Cpus];
            const auto shared = lane.front();
            // Unsigned ages also work across a counter wrap.
            if (shared && (!local || order_[0] - order_[shared] > order_[0] - order_[local])) {
                lane.unlink(shared);
                masks_[shared] = 0;
                --size_;
                return shared - 1;
            }
        }
        if (!local)
            return N;
        unlink(local);
        return local - 1;
    }
};

// Compact FIFO for the common case of at most eight runnable tasks.
// Matching byte positions in ids_ and masks_ hold a slot plus one and its
// affinity. The oldest eligible task is the lowest set bit of a bit plane.
// Promote in FIFO order on the ninth entry. Stay indexed until empty.
template <unsigned N, unsigned Cpus> class Ready {
    ReadyLanes<N, Cpus> lanes_;
    xc::u64 ids_{}, masks_{};
    unsigned used_{};
    static constexpr xc::u64 ones = 0x0101010101010101ull;

    xc::u64 find(unsigned slot) const {
        const auto mismatch = ids_ ^ ((slot + 1) * ones);
        // A matching byte is zero. Subtraction can borrow from higher
        // bytes, so only the first set bit is meaningful.
        return (mismatch - ones) & ~mismatch & (ones << 7);
    }

    unsigned extract(xc::u64 match) {
        const auto bit = __builtin_ctzll(match) & ~7u;
        const auto low = (1ull << bit) - 1;
        const auto id = xc::u8(ids_ >> bit);
        ids_ = (ids_ & low) | ((ids_ >> 8) & ~low);
        masks_ = (masks_ & low) | ((masks_ >> 8) & ~low);
        used_ -= 8;
        return id - 1;
    }

    void promote() {
        for (unsigned i = 0; i < 8; ++i) {
            lanes_.push(xc::u8(ids_) - 1, xc::u8(masks_));
            ids_ >>= 8;
            masks_ >>= 8;
        }
        used_ = 0;
    }

  public:
    void configure(unsigned cpus) {
        if (used_)
            __builtin_trap();
        lanes_.configure(cpus);
    }

    unsigned count() const { return used_ / 8 + lanes_.count(); }

    bool contains(unsigned slot) const { return used_ ? bool(find(slot)) : lanes_.contains(slot); }

    unsigned eligible(unsigned cpu) const {
        return used_ ? __builtin_popcountll(masks_ & (ones << cpu)) : lanes_.eligible(cpu);
    }

    void erase(unsigned slot) {
        if (!used_)
            return lanes_.erase(slot);
        if (const auto match = find(slot))
            extract(match);
    }

    void push(unsigned slot, xc::u64 mask) {
        if (lanes_.count())
            return lanes_.push(slot, mask);
        if (slot >= N || !mask || mask > lanes_.online_mask())
            __builtin_trap();
        if (used_) {
            if (const auto match = find(slot))
                extract(match);
        }
        if (used_ == 64) {
            promote();
            return lanes_.push(slot, mask);
        }
        ids_ |= xc::u64(slot + 1) << used_;
        masks_ |= mask << used_;
        used_ += 8;
    }

    [[nodiscard]] unsigned take(unsigned cpu) {
        if (lanes_.count())
            return lanes_.take(cpu);
        const auto match = masks_ & (ones << cpu);
        return match ? extract(match) : N;
    }
};
} // namespace kernel::index
