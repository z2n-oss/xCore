#pragma once
#include <xc/base.hpp>
#include <xc/ownership.hpp>

namespace kernel::index {
using namespace xc;

// Backend::allocate returns an aligned zeroed physical page or zero on failure.
// Backend::data maps it to a u64 array. Backend::release drops ownership.
// The region serializes modifications and retains this index until its last
// mapping or handle disappears.
template <class Backend, unsigned Inline> class Pages {
    static constexpr unsigned fanout = page_size / sizeof(u64);
    static constexpr unsigned bits = __builtin_ctz(fanout);
    static_assert(Inline && (fanout & (fanout - 1)) == 0);

    u64 roots_[Inline]{};
    u64 capacity_{};
    unsigned height_{};

    static u64 load(const u64 &slot) { return __atomic_load_n(&slot, __ATOMIC_ACQUIRE); }

    static u64 publish(u64 &slot, u64 value) {
        __atomic_store_n(&slot, value, __ATOMIC_RELEASE);
        return value;
    }

    // Build a missing suffix while it is still private. All children and
    // the final data page must exist before attaching it to the old tree.
    static u64 grow(u64 &entry, u64 page, unsigned height, u64 prepared) {
        if (!height)
            return publish(entry, prepared ? prepared : Backend::allocate());
        UniqueResource<u64, Backend::release> node{Backend::allocate()};
        if (!node)
            return 0;
        const auto digit = (page >> (height - bits)) & (fanout - 1);
        const auto result = grow(Backend::data(node.get())[digit], page, height - bits, prepared);
        if (result)
            publish(entry, node.release());
        return result;
    }

    static void destroy(u64 pa, unsigned height, typename Backend::Batch &batch) {
        if (height) {
            auto *entries = Backend::data(pa);
            for (unsigned i = 0; i < fanout; ++i)
                if (entries[i])
                    destroy(entries[i], height - bits, batch);
        }
        batch.add(pa);
    }

    [[gnu::noinline]] u64 initialize(u64 page, u64 capacity, u64 prepared) {
        if (capacity > ~u64{} / page_size)
            return 0;
        unsigned height = 0;
        for (auto top = capacity - 1; top >= Inline; top >>= bits)
            height += bits;
        const auto pa = grow(roots_[page >> height], page, height, prepared);
        if (pa) {
            height_ = height;
            publish(capacity_, capacity);
        }
        return pa;
    }

    // The exclusive owner already removed every translation of the leaf.
    // Empty subtrees return their own backing page as the walk unwinds.
    static bool remove(u64 &entry, u64 page, unsigned height) {
        if (!entry)
            return false;
        if (height) {
            auto *slots = Backend::data(entry);
            const auto index = (page >> (height - bits)) & (fanout - 1);
            if (!remove(slots[index], page, height - bits))
                return false;
            for (unsigned i = 0; i < fanout; ++i)
                if (slots[i])
                    return true;
        }
        Backend::release(entry);
        entry = 0;
        return true;
    }

    static u64 resident(u64 &entry, bool allocate, u64 prepared) {
        if (!entry && allocate)
            return publish(entry, prepared ? prepared : Backend::allocate());
        return entry;
    }

  public:
    static constexpr u64 two_level_capacity = u64(Inline) * fanout * fanout;

    // The owner pins all frames. A reader sees either an empty slot or
    // a complete subtree published by the serialized writer.
    [[nodiscard]] u64 lookup(u64 page, u64 capacity) const {
        if (page >= capacity || load(capacity_) != capacity)
            return 0;
        auto height = height_;
        auto frame = load(roots_[page >> height]);
        while (frame && height) {
            height -= bits;
            const auto digit = (page >> height) & (fanout - 1);
            frame = load(Backend::data(frame)[digit]);
        }
        return frame;
    }

    Pages() = default;
    Pages(const Pages &) = delete ("each index owns its resident frames");
    Pages &operator=(const Pages &) = delete ("each index owns its resident frames");

    ~Pages() {
        if (!capacity_)
            return;
        typename Backend::Batch batch;
        for (auto root : roots_)
            if (root)
                destroy(root, height_, batch);
    }

    // No concurrent readers. A missing edge skips the rest of the
    // entire subtree. The caller's capacity is also the end sentinel.
    [[nodiscard]] u64 next(u64 page, u64 capacity) const {
        if (capacity_ != capacity)
            return capacity;
        while (page < capacity) {
            auto height = height_;
            auto frame = roots_[page >> height];
            while (frame && height) {
                height -= bits;
                frame = Backend::data(frame)[(page >> height) & (fanout - 1)];
            }
            if (frame)
                return page;
            page = ((page >> height) + 1) << height;
        }
        return capacity;
    }

    void discard(u64 page) {
        if (page >= capacity_)
            return;
        auto &root = roots_[page >> height_];
        if (remove(root, page, height_) && !root && capacity_ > Inline && capacity_ <= fanout)
            capacity_ = 0;
    }

    // If the caller supplies a prepared frame, ownership passes only
    // when this call returns that same physical address.
    [[nodiscard]] u64 frame(u64 page, u64 capacity, bool allow_allocation, u64 prepared = 0) {
        if (page >= capacity)
            return 0;
        if (capacity_ != capacity) [[unlikely]]
            return (!capacity_ && allow_allocation) ? initialize(page, capacity, prepared) : 0;
        // The smallest objects are direct. A one-page index has a known
        // resident root once the first successful fault fixed the capacity.
        if (capacity <= Inline)
            return resident(roots_[page], allow_allocation, prepared);
        if (capacity <= fanout)
            return resident(Backend::data(roots_[0])[page], allow_allocation, prepared);
        auto height = height_;
        auto *entry = &roots_[page >> height];
        while (*entry && height) {
            height -= bits;
            const auto digit = (page >> height) & (fanout - 1);
            entry = Backend::data(*entry) + digit;
        }
        if (*entry || !allow_allocation)
            return *entry;
        return grow(*entry, page, height, prepared);
    }
};
} // namespace kernel::index
