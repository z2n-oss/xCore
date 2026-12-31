#pragma once
#include "frames.hpp"
#include "tlb.hpp"
#include "index/ranges.hpp"
#include <xc/result.hpp>

namespace kernel::vm {
inline constexpr u64 user_min = index::minimum_address, user_end = index::end_address;

struct Counters {
    // Interrupts are masked and only the owner updates these fields.
    // Readers sample them independently without contending on each fault.
    struct LocalCount {
        u64 value{};

        u64 read() const { return __atomic_load_n(&value, __ATOMIC_RELAXED); }

        void add(u64 n = 1) { __atomic_store_n(&value, read() + n, __ATOMIC_RELAXED); }
    };

    struct alignas(64) Events {
        LocalCount demand_faults, cow_copies;
        LocalCount batches, targets, acknowledged, departures, ipis, full;
        LocalCount drains, drain_targets;
    };

    Events per_cpu[abi::max_cpus];
    Events &local();

    u32 active_snapshots, snapshot_peak;
};

extern Counters counters;

// A process holds its VM lock when publishing or revoking translations.
// CPUs can retire their own bit without waiting for any lock.
class Residency {
    u32 mask_{};
    u32 evict_{};
    Shootdown request_;
    u32 targets_{};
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

    void enter(unsigned cpu) { __atomic_fetch_or(&mask_, 1u << cpu, __ATOMIC_RELEASE); }

    void leave(unsigned cpu) { __atomic_fetch_and(&mask_, ~(1u << cpu), __ATOMIC_RELEASE); }

    [[nodiscard]] u32 readers() const { return __atomic_load_n(&mask_, __ATOMIC_ACQUIRE); }

    // The CPU may have interrupts masked while waiting for another
    // lock. Poll the same request at each such wait point.
    bool evicting() const { return __atomic_load_n(&evict_, __ATOMIC_ACQUIRE); }

    void service(unsigned cpu);
    [[nodiscard]] bool issue(u64 address, usize pages);
    void finish();
    void revoke();
    void replace(u64 va, u64 &translation, u64 value);
};

// A short unmap can overlap remote invalidation with the area-index edits.
// A contiguous run of at most 64 leaves crosses at most one boundary at
// each level. No allocation, even when an unmap is reclaiming the last RAM.
class [[nodiscard]] Retirement {
  public:
    static constexpr unsigned max_leaves = 64;

  private:
    static_assert(max_leaves <= 512);
    static_assert(max_leaves + 2 * 3 <= FrameBatch::capacity);
    FrameBatch frames_;
    bool drained_{};
    Residency *pending_{};
    bool detached_{};

  public:
    Retirement() = default;
    Retirement(const Retirement &) = delete;
    Retirement &operator=(const Retirement &) = delete;
    ~Retirement();

    void drain(Residency &residents);
    void add(u64 pa, bool table = false);
    void publish(Residency &residents, u64 first, usize pages);
};

// One lower-half x86-64 page tree per address space. A private leaf owns
// one frame reference even while its effective protection is Access::none.
class PageTable {
    u64 root_{};

    struct Path;
    enum class Walk { lookup, install, erase };
    template <Walk mode> u64 *walk(u64 va, Path &path, u64 *skip = nullptr);
    u64 *lookup(u64 va, u64 *skip = nullptr);
    template <class F>
    bool visit(u64 base, u64 end, bool erase, F fn, Retirement *retired = nullptr);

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
    void change(u64 base, u64 end, Access access, bool erase, Retirement &retired);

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

        [[nodiscard]] bool copy(u64 base, u64 end, PageTable &child, u64 destination);
    };
};
} // namespace kernel::vm
