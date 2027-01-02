#pragma once
#include "pages.hpp"
#include "../sync.hpp"
#include <new>

namespace kernel::index {
// A region has a fixed size. Its owner pins all pages, including index
// blocks, until the last reference disappears. Never move a published key
// or recycle its slot while a reader can still reach it.
template <class Backend, unsigned Lanes = 16, unsigned Inline = 12, unsigned Bits = 1>
class SharedPages {
    static_assert(Lanes && !(Lanes & (Lanes - 1)) && Inline > 1 && Bits >= 1 && Bits <= 4);
    static constexpr unsigned children = 1u << Bits;
    static constexpr unsigned rechecks = 32;

    template <class T> static T *map(u64 pa) { return reinterpret_cast<T *>(Backend::data(pa)); }

    template <class T> static void dispose(u64 pa) {
        map<T>(pa)->~T();
        Backend::release(pa);
    }

    // Build the first entry privately. On failure destroy the incomplete
    // node and return its backing page before releasing the writer lock.
    template <class T, class F> static u64 install(u64 &slot, F first) {
        static_assert(sizeof(T) <= page_size);
        UniqueResource<u64, dispose<T>> node{Backend::allocate()};
        if (!node)
            return 0;
        auto *object = ::new (Backend::data(node.get())) T{};
        const auto pa = first(*object);
        if (pa)
            __atomic_store_n(&slot, node.release(), __ATOMIC_RELEASE);
        return pa;
    }

    struct Cell {
        u64 key{}, frame{};
    };

    // A complete probe with a zero frame denotes allocation failure.
    struct Probe {
        bool complete;
        u64 frame;
    };

    template <unsigned N> struct Bucket {
        Cell cells[N]{};
        unsigned used{};
        u64 present{};

        // Keep the batch off the recursive path through child blocks.
        [[gnu::noinline]] ~Bucket() {
            if (!used)
                return;
            typename Backend::Batch batch;
            for (auto &cell : cells)
                if (cell.frame)
                    batch.add(cell.frame);
        }

        template <bool write> Probe probe(u64 page, u64 hash) {
            // Every bucket keeps at least one empty slot. Only the writer
            // needs the occupancy count. Readers stop at the first hole.
            // Most lookups cross a nearly full inline bucket. Reject a
            // definite miss in one load. A positive bit is only a hint.
            const auto bit = u64{1} << (hash >> 58);
            if constexpr (N == Inline && !write)
                if (!(__atomic_load_n(&present, __ATOMIC_ACQUIRE) & bit))
                    return {};
            auto i = unsigned(hash >> 32) % N;
            for (;;) {
                auto &cell = cells[i];
                const auto pa = __atomic_load_n(&cell.frame, __ATOMIC_ACQUIRE);
                if (!pa) {
                    if constexpr (write) {
                        constexpr unsigned limit = N == Inline ? N - 1 : (N * 3 / 4);
                        if (used < limit) {
                            const auto data = Backend::allocate();
                            if (data) {
                                if constexpr (N == Inline) {
                                    const auto prior = __atomic_load_n(&present, __ATOMIC_RELAXED);
                                    __atomic_store_n(&present, prior | bit, __ATOMIC_RELAXED);
                                }
                                cell.key = page;
                                __atomic_store_n(&cell.frame, data, __ATOMIC_RELEASE);
                                ++used;
                            }
                            return {true, data};
                        }
                    }
                    return {};
                }
                if (cell.key == page)
                    return {true, pa};
                if (++i == N)
                    i = 0;
            }
        }
    };

    static constexpr unsigned slots = (page_size - (children + 2) * sizeof(u64)) / sizeof(Cell);

    struct Block {
        u64 links[children]{};
        Bucket<slots> keys{};

        ~Block() {
            for (auto pa : links)
                if (pa)
                    dispose<Block>(pa);
        }
    };

    struct alignas(64) Lane {
        BlockingLock lock{contention::Group::region};
        u64 root{};
        Bucket<Inline> keys{};

        ~Lane() {
            if (root)
                dispose<Block>(root);
        }

        template <bool write> u64 walk(u64 page, u64 hash) {
            if (auto result = keys.template probe<write>(page, hash); result.complete)
                return result.frame;
            // A full block retains its old keys. Every descent consumes
            // another digit of a permutation. Even adversarial offsets
            // cannot share all digits, so the path is bounded by 64 bits.
            auto *link = &root;
            auto path = hash / Lanes;
            while (auto pa = __atomic_load_n(link, __ATOMIC_ACQUIRE)) {
                auto *block = map<Block>(pa);
                if (auto result = block->keys.template probe<write>(page, hash); result.complete)
                    return result.frame;
                link = &block->links[path % children];
                path /= children;
            }
            if constexpr (write)
                return install<Block>(*link, [&](Block &block) {
                    return block.keys.template probe<true>(page, hash).frame;
                });
            return 0;
        }
    };

    struct Directory {
        Lane units[Lanes]{};
    };

    using Dense = Pages<Backend, 2>;
    Dense dense_;
    BlockingLock lock_{contention::Group::region};
    u64 directory_{};

    // A concurrent fault on this page often publishes it before the end
    // of one turn. A distinct miss must still get a bounded queue position.
    template <class Read, class Insert>
    static u64 resolve(BlockingLock &lock, bool create, Read read, Insert insert) {
        const auto pa = read();
        if (pa || !create)
            return pa;
        for (unsigned i = 0; i < rechecks && lock.busy(); ++i) {
            arch::relax();
            if (const auto result = read())
                return result;
        }
        BlockingGuard guard(lock);
        return insert();
    }

    u64 sparse(u64 page, bool create) {
        const auto product = page * 0x9e3779b97f4a7c15ull;
        const auto hash = product ^ (product >> 32);
        const auto home = hash % Lanes;
        auto directory = __atomic_load_n(&directory_, __ATOMIC_ACQUIRE);
        if (!directory) {
            if (!create)
                return 0;
            BlockingGuard guard(lock_);
            directory = directory_;
            if (!directory)
                return install<Directory>(directory_, [&](Directory &dir) {
                    return dir.units[home].template walk<true>(page, hash);
                });
        }
        auto &lane = map<Directory>(directory)->units[home];
        return resolve(
            lane.lock, create, [&] { return lane.template walk<false>(page, hash); },
            [&] { return lane.template walk<true>(page, hash); });
    }

  public:
    // Exclusive objects use the ordered radix index for all capacities.
    // Their single mapping owner provides all exclusion. They never
    // publish shared readers or initialize the hashed directory.
    Dense &exclusive() { return dense_; }

    ~SharedPages() {
        if (directory_)
            dispose<Directory>(directory_);
    }

    u64 frame(u64 page, u64 capacity, bool create) {
        if (page >= capacity)
            return 0;
        if (capacity > Dense::two_level_capacity)
            return sparse(page, create);
        return resolve(
            lock_, create, [&] { return dense_.lookup(page, capacity); },
            [&] { return dense_.frame(page, capacity, true); });
    }
};
} // namespace kernel::index
