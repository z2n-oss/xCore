#pragma once
#include <xc/base.hpp>

namespace kernel::contention {
using namespace xc;

enum class Group : unsigned { scheduler, vm, region, pool, frames, handles, route, word, count };
inline constexpr unsigned groups = unsigned(Group::count);

struct Metric {
    u64 taken, queued, missed, wait_tsc, held_tsc, longest_wait, longest_hold;
    // Number of times this group was acquired under each other group.
    u64 under[groups];
};

struct Report {
    char signature[8] = "XCLOCKS";
    Metric metrics[groups]{};
};

#ifdef XCORE_LOCK_PROFILE
class Probe {
    Group group_;
    u64 start_{};

  public:
    constexpr explicit Probe(Group group) : group_(group) {}

    static u64 timestamp();
    void acquired(u64 queued_at);
    void missed() const;
    void released();
};

void begin();
void dump();
#else
struct Probe {
    constexpr explicit Probe(Group) {}

    static constexpr u64 timestamp() { return 0; }

    void acquired(u64) {}

    void missed() const {}

    void released() {}
};

inline void begin() {}

inline void dump() {}
#endif
} // namespace kernel::contention
