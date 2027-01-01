#pragma once
#include "word_queues.hpp"
#include "sync.hpp"
#include "vm/metadata.hpp"

namespace kernel {
struct Thread;
using WordIndex = index::WaitTree<Thread>;

// One address space or shared region owns each domain. The protected
// index needs no knowledge of translations, process gates or timers.
struct alignas(64) WordDomain {
    TicketLock lock{contention::Group::word};
    index::WordQueues<Thread, WordIndex> queues;
    u64 issued{}; // Shared arrivals are ordered across gate handoffs.
};

// A process or mapping pin covers every lookup. The initially empty
// directory can be installed once and is retired with its owner.
class WordDirectory {
    static constexpr usize width = page_size / sizeof(WordDomain);
    static_assert(width && !(width & (width - 1)) && width <= 256);

    struct Page {
        WordDomain lanes[width];
    };

    static_assert(sizeof(Page) == page_size && __is_trivially_destructible(Page));

    u64 page_{};

    Page *get() const {
        const auto page = __atomic_load_n(&page_, __ATOMIC_ACQUIRE);
        return page ? vm::direct<Page>(page) : nullptr;
    }

  public:
    WordDirectory() = default;
    WordDirectory(const WordDirectory &) = delete;
    WordDirectory &operator=(const WordDirectory &) = delete;

    ~WordDirectory() { reset(); }

    // Only the final owner can retire the directory.
    void reset() {
        if (page_) {
            vm::release_metadata(page_);
            page_ = 0;
        }
    }

    static u8 lane(u64 key) {
        // Take the high bits of the multiplicative hash. Low bits retain
        // the power-of-two stride of aligned objects.
        constexpr unsigned bits = __builtin_ctzll(width);
        const auto product = (key / sizeof(u32)) * 0x9e3779b97f4a7c15ull;
        return product >> (64 - bits);
    }

    WordDomain *lookup(u8 lane) const {
        auto *page = get();
        return page ? &page->lanes[lane] : nullptr;
    }

    WordDomain *install(u8 lane) {
        vm::MetadataFrame frame{vm::metadata_frame()};
        if (!frame)
            return lookup(lane);
        auto *fresh = ::new (vm::direct(frame.get())) Page{};
        u64 existing = 0;
        if (!__atomic_compare_exchange_n(&page_, &existing, frame.get(), false, __ATOMIC_SEQ_CST,
                                         __ATOMIC_ACQUIRE))
            return &vm::direct<Page>(existing)->lanes[lane];
        (void)frame.release();
        return &fresh->lanes[lane];
    }

    bool pending() const {
        if (auto *page = get())
            for (auto &lane : page->lanes)
                if (lane.queues.pending())
                    return true;
        return false;
    }

    void each(auto visit) {
        if (auto *page = get())
            for (auto &lane : page->lanes)
                if (lane.queues.pending())
                    visit(lane);
    }
};
} // namespace kernel
