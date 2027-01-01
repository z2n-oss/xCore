#pragma once
#include <xc/base.hpp>

namespace kernel::contention {
using namespace xc;

enum class Group : unsigned {
    process,
    vm,
    region,
    pool,
    frames,
    handles,
    route,
    word,
    timer,
    control,
    device,
    directory,
    count
};
inline constexpr unsigned groups = unsigned(Group::count);

struct Metric {
    u64 taken, queued, missed, wait_tsc, held_tsc, longest_wait, longest_hold;
    // Number of times this group was acquired under each other group.
    u64 under[groups];
};

struct Report {
    char signature[8] = "XCLOCK2";
    u32 cpu_count{};
    u32 group_count{groups};
    Metric metrics[groups]{};
};

static_assert(sizeof(Metric) == (7 + groups) * sizeof(u64));
static_assert(sizeof(Report) == 16 + groups * sizeof(Metric));

#ifdef XCORE_LOCK_PROFILE
inline constexpr bool profiling = true;

// Lives only in the diagnostic kernel. Each copy holds its own VM lock.
class SnapshotProbe {
    bool snapshot_;

  public:
    explicit SnapshotProbe(bool snapshot);
    SnapshotProbe(const SnapshotProbe &) = delete;
    SnapshotProbe &operator=(const SnapshotProbe &) = delete;
    ~SnapshotProbe();
};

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
inline constexpr bool profiling = false;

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
