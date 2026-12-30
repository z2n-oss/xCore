#pragma once
#include "frames.hpp"
#include "index/ranges.hpp"
#include <xc/abi.hpp>

namespace kernel::vm {
inline constexpr u64 user_min = index::minimum_address, user_end = index::end_address;

struct Counters {
    u64 demand_faults, cow_copies;
};

extern Counters counters;

// One lower-half x86-64 page tree per address space. A private leaf owns
// one frame reference even while its effective protection is Access::none.
class PageTable {
    u64 root_{};

    u64 *walk(u64 va, bool create, u64 *skip = nullptr);
    void prune(u64 va);
    template <class F> bool visit(u64 base, u64 end, bool erase, F fn);

  public:
    u64 root() const { return root_; }

    bool create();
    void destroy();
    bool insert(u64 va, u64 pa, Access access, bool owned);
    u64 acquire(u64 va, bool writing, bool allow_allocation);
    void change(u64 base, u64 end, Access access, bool erase);
    bool share(u64 base, u64 end, PageTable &child, u64 destination);
};
} // namespace kernel::vm
