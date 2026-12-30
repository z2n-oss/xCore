#pragma once
#include "frames.hpp"
#include "index/ranges.hpp"
#include <xc/abi.hpp>

namespace kernel::vm {
inline constexpr u64 user_min = index::minimum_address, user_end = index::end_address;

struct Counters {
    u64 demand_faults, cow_copies;
    u32 active_snapshots, snapshot_peak;
};

extern Counters counters;

// A process holds its VM lock when publishing or revoking translations.
// CPUs can retire their own bit without waiting for any lock.
class Residency {
    u32 mask_{};
    u32 evict_{};

  public:
    void enter(unsigned cpu) { __atomic_fetch_or(&mask_, 1u << cpu, __ATOMIC_RELEASE); }

    void leave(unsigned cpu) { __atomic_fetch_and(&mask_, ~(1u << cpu), __ATOMIC_RELEASE); }

    [[nodiscard]] u32 readers() const { return __atomic_load_n(&mask_, __ATOMIC_ACQUIRE); }

    // The CPU may have interrupts masked while waiting for another
    // lock. Poll the same request at each such wait point.
    bool evicting() const { return __atomic_load_n(&evict_, __ATOMIC_ACQUIRE); }

    void revoke();
    void replace(u64 va, u64 &translation, u64 value);
};

// One lower-half x86-64 page tree per address space. A private leaf owns
// one frame reference even while its effective protection is Access::none.
class PageTable {
    u64 root_{};

    struct Path;
    enum class Walk { lookup, install, erase };
    template <Walk mode> u64 *walk(u64 va, Path &path, u64 *skip = nullptr);
    u64 *lookup(u64 va, u64 *skip = nullptr);
    template <class F> bool visit(u64 base, u64 end, bool erase, F fn);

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
    u64 acquire(u64 va, bool writing, bool allow_allocation);
    void change(u64 base, u64 end, Access access, bool erase);
    bool share(u64 base, u64 end, PageTable &child, u64 destination);
};
} // namespace kernel::vm
