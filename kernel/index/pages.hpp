#pragma once
#include <xc/base.hpp>
#include <xc/ownership.hpp>

namespace kernel::index {
using namespace xc;

// Sparse objects spanning more than two page-table levels use a tree of
// hash leaves. A branch selects a digit on which its keys actually differ.
// The selected digit is fixed below that branch and never selected again
// on the same path. Thus even skewed input cannot grow an overflow chain.
template <class Backend, unsigned Bits> class SparsePages {
    static_assert(Bits >= 1 && Bits <= 4);
    static constexpr unsigned branches = 1u << Bits;
    static constexpr unsigned slots = page_size / (2 * sizeof(u64)) - 1;
    static constexpr unsigned limit = slots * 3 / 4;
    static constexpr u64 tag = 63;
    using Frame = UniqueResource<u64, Backend::release>;

    // Multiplication by an odd value permutes the keys. The digit and the
    // initial probe position use different parts of this permutation.
    static u64 hash(u64 page) { return page * 0x9e3779b97f4a7c15ull; }

    static unsigned digit(u64 hash, unsigned shift) { return (hash >> shift) & (branches - 1); }

    static unsigned position(const u64 *block, u64 page) {
        const auto h = hash(page);
        unsigned i = 2 + unsigned(h ^ (h >> 32)) % slots * 2;
        while (block[i + 1] && block[i] != page)
            i = i == slots * 2 ? 2 : i + 2;
        return i;
    }

    static void insert(u64 *block, unsigned i, u64 page, u64 frame) {
        block[i] = page;
        block[i + 1] = frame;
        ++block[0];
    }

    static bool split(u64 &entry, u64 page, u64 frame) {
        auto *old = Backend::data(entry);
        u64 differing = 0;
        for (unsigned i = 2; i <= 2 * slots; i += 2)
            if (old[i + 1])
                differing |= hash(old[i]) ^ hash(page);

        // A full leaf has 191 distinct keys. They cannot share 57 high
        // bits, so shift is always positive. Store it in the aligned node
        // address. A zero tag identifies a leaf.
        const auto shift = 64 - (unsigned(__builtin_clzll(differing)) / Bits + 1) * Bits;
        Frame children[branches];
        auto stage = [&](u64 key, u64 value) {
            auto &child = children[digit(hash(key), shift)];
            if (!child) {
                child.reset(Backend::allocate());
                if (!child)
                    return false;
            }
            auto *block = Backend::data(child.get());
            insert(block, position(block, key), key, value);
            return true;
        };

        // Until every child exists the old leaf owns all previous data
        // pages. Staged blocks only borrow those addresses.
        for (unsigned i = 2; i <= 2 * slots; i += 2)
            if (old[i + 1] && !stage(old[i], old[i + 1]))
                return false;
        if (!stage(page, frame))
            return false;

        for (unsigned i = 0; i < branches; ++i)
            old[i] = children[i].release();
        entry |= shift;
        return true;
    }

    [[gnu::noinline]] static u64 add(u64 &entry, u64 page) {
        Frame pending;
        if (!entry) {
            pending.reset(Backend::allocate());
            if (!pending)
                return 0;
        }
        Frame data{Backend::allocate()};
        if (!data)
            return 0;
        auto *block = Backend::data(entry ? entry : pending.get());
        if (block[0] < limit)
            insert(block, position(block, page), page, data.get());
        else if (!split(entry, page, data.get()))
            return 0;
        if (pending)
            entry = pending.release();
        return data.release();
    }

  public:
    static u64 frame(u64 &root, u64 page, bool allocate) {
        auto *entry = &root;
        while (*entry & tag) {
            const auto shift = unsigned(*entry & tag);
            entry = Backend::data(*entry & ~tag) + digit(hash(page), shift);
        }
        if (*entry) {
            const auto *block = Backend::data(*entry);
            if (const auto pa = block[position(block, page) + 1])
                return pa;
        }
        return allocate ? add(*entry, page) : 0;
    }

    static void destroy(u64 root) {
        auto *block = Backend::data(root & ~tag);
        if (root & tag) {
            for (unsigned i = 0; i < branches; ++i)
                if (block[i])
                    destroy(block[i]);
        } else {
            for (unsigned i = 3; i <= 2 * slots + 1; i += 2)
                if (block[i])
                    Backend::release(block[i]);
        }
        Backend::release(root & ~tag);
    }
};

// Backend::allocate returns an aligned zeroed physical page or zero on failure.
// Backend::data maps it to a u64 array. Backend::release drops ownership.
// The region serializes modifications and retains this index until its last
// mapping or handle disappears.
template <class Backend, unsigned Inline = 2, unsigned BranchBits = 3> class Pages {
    static constexpr unsigned fanout = page_size / sizeof(u64);
    static constexpr unsigned bits = __builtin_ctz(fanout);
    static_assert(Inline && (fanout & (fanout - 1)) == 0);

    using Sparse = SparsePages<Backend, BranchBits>;
    static constexpr u64 cutoff = u64(Inline) * fanout * fanout;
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
    static u64 grow(u64 &entry, u64 page, unsigned height) {
        if (!height)
            return publish(entry, Backend::allocate());
        UniqueResource<u64, Backend::release> node{Backend::allocate()};
        if (!node)
            return 0;
        const auto digit = (page >> (height - bits)) & (fanout - 1);
        const auto result = grow(Backend::data(node.get())[digit], page, height - bits);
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

    [[gnu::noinline]] u64 initialize(u64 page, u64 capacity) {
        if (capacity > ~u64{} / page_size)
            return 0;
        if constexpr (BranchBits) {
            if (capacity > cutoff) {
                auto pa = Sparse::frame(roots_[0], page, true);
                if (pa)
                    publish(capacity_, capacity);
                return pa;
            }
        }
        unsigned height = 0;
        for (auto top = capacity - 1; top >= Inline; top >>= bits)
            height += bits;
        const auto pa = grow(roots_[page >> height], page, height);
        if (pa) {
            height_ = height;
            publish(capacity_, capacity);
        }
        return pa;
    }

    static u64 resident(u64 &entry, bool allocate) {
        if (!entry && allocate)
            return publish(entry, Backend::allocate());
        return entry;
    }

  public:
    static constexpr bool sparse(u64 size) { return BranchBits && size > cutoff; }

    // An owning RegionRef pins every reachable frame. Inline and radix
    // slots change once, from zero to a complete subtree. Sparse leaves
    // can be split in place and always need the writer lock.
    [[nodiscard]] u64 lookup(u64 page, u64 capacity) const {
        if (page >= capacity || sparse(capacity) || load(capacity_) != capacity)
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
        if constexpr (BranchBits)
            if (capacity_ > cutoff) {
                Sparse::destroy(roots_[0]);
                return;
            }
        if (!capacity_)
            return;
        typename Backend::Batch batch;
        for (auto root : roots_)
            if (root)
                destroy(root, height_, batch);
    }

    [[nodiscard]] u64 frame(u64 page, u64 capacity, bool allow_allocation) {
        if (page >= capacity)
            return 0;
        if (capacity_ != capacity) [[unlikely]]
            return (!capacity_ && allow_allocation) ? initialize(page, capacity) : 0;
        // The smallest objects are direct. A one-page index has a known
        // resident root once the first successful fault fixed the capacity.
        if (capacity <= Inline)
            return resident(roots_[page], allow_allocation);
        if (capacity <= fanout)
            return resident(Backend::data(roots_[0])[page], allow_allocation);
        if constexpr (BranchBits)
            if (capacity > cutoff)
                return Sparse::frame(roots_[0], page, allow_allocation);
        auto height = height_;
        auto *entry = &roots_[page >> height];
        while (*entry && height) {
            height -= bits;
            const auto digit = (page >> height) & (fanout - 1);
            entry = Backend::data(*entry) + digit;
        }
        if (*entry || !allow_allocation)
            return *entry;
        return grow(*entry, page, height);
    }
};
} // namespace kernel::index
