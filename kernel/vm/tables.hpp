#pragma once
#include "frames.hpp"
#include "diag/counter.hpp"
#include "tlb.hpp"
#include "index/ranges.hpp"
#include <xc/result.hpp>

namespace kernel::vm {
inline constexpr u64 user_min = index::minimum_address, user_end = index::end_address;

struct Counters {
    struct alignas(64) Events {
        LocalCount demand_faults, cow_copies;
        LocalCount batches, targets, acknowledged, departures, ipis, full;
        LocalCount drains, drain_targets;
    };

    arch::PerCpu<Events> per_cpu;
    Events &local();
};

extern Counters counters;

// A process holds its VM lock when publishing or revoking translations.
// CPUs can retire their own bit without waiting for any lock.
class Residency {
    friend class PageTable;
    u32 evict_{};
    Shootdown request_;
    u64 revision_{};

    // Only a VM writer advances this generation. Invalidate even with
    // no current readers, since a CPU may retain a hint across re-entry.
    void advance() {
        const auto before = revision();
        if (before != ~u64{})
            __atomic_store_n(&revision_, before + 1, __ATOMIC_RELEASE);
    }

  public:
    u64 revision() const { return __atomic_load_n(&revision_, __ATOMIC_ACQUIRE); }

    void enter(unsigned cpu) { request_.enter(cpu); }

    void leave(unsigned cpu) { request_.leave(cpu); }

    [[nodiscard]] bool readers() const { return request_.readers(); }

    // The CPU may have interrupts masked while waiting for another
    // lock. Poll the same request at each such wait point.
    bool evicting() const { return __atomic_load_n(&evict_, __ATOMIC_ACQUIRE); }

    void service(unsigned cpu);
    // Only the writer consumes the number of published targets.
    [[nodiscard]] unsigned issue(u64 address, usize pages);
    void finish(unsigned targets);

    void invalidate(u64 address, usize pages) {
        if (const auto targets = issue(address, pages))
            finish(targets);
    }

    void revoke();
    void replace(u64 va, u64 &translation, u64 value);
};

class PageTable;

// Transfer detached references to a bounded batch until remote
// translations retire. Any contiguous run of up to 64 leaves crosses
// at most one boundary at each of the three levels.
class [[nodiscard]] Retirement {
  public:
    static constexpr unsigned guaranteed_leaves = FrameBatch::chunk;

  private:
    static_assert(guaranteed_leaves <= 512);
    static_assert(guaranteed_leaves + 2 * 3 <= FrameBatch::capacity);
    FrameBatch frames_;
    Residency &root_;
    unsigned pending_{};
    bool drained_{}, detached_{};

    friend class PageTable;
    void add(u64 pa, bool table = false);
    void publish(u64 first, usize pages);

  public:
    Retirement(PageTable &table, u64 base, u64 end, Access access, bool erase);
    Retirement(const Retirement &) = delete;
    Retirement &operator=(const Retirement &) = delete;
    ~Retirement();
};

// One lower-half x86-64 page tree per address space. A private leaf owns
// one frame reference even while its effective protection is Access::none.
class PageTable {
    friend class Retirement;
    void change(u64 base, u64 end, Access access, bool erase, Retirement &retired);
    u64 root_{};

    struct Path;
    enum class Walk { lookup, install, track };
    template <Walk mode> u64 *walk(u64 va, Path &path, u64 *skip = nullptr);
    u64 *lookup(u64 va);
    template <class F> bool visit(u64 base, u64 end, F fn, Retirement *erase = nullptr);

  public:
    Residency residents;

    PageTable() = default;
    PageTable(const PageTable &) = delete;
    PageTable &operator=(const PageTable &) = delete;

    ~PageTable() {
        if (root_)
            destroy();
    }

    u64 root() const { return root_; }

    bool create();
    void destroy();
    bool insert(u64 va, u64 pa, Access access, bool owned);
    [[nodiscard]] Result<u64> acquire(u64 va, bool writing, bool privileged);

    // Cover all source ranges in a snapshot or fork. Complete a partial
    // downgrade even if construction of a later leaf fails.
    class [[nodiscard]] Sharing {
        PageTable &source_;
        u64 first_{user_end}, limit_{};

      public:
        explicit Sharing(PageTable &source) : source_(source) {}

        Sharing(const Sharing &) = delete;
        Sharing &operator=(const Sharing &) = delete;
        ~Sharing();

        [[nodiscard]] bool copy(u64 base, u64 end, PageTable &child, u64 destination,
                                Access access);
    };
};
} // namespace kernel::vm
