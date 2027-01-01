#pragma once
#include <xc/base.hpp>

namespace kernel::contention {
using namespace xc;

enum class Group : unsigned {
    scheduler,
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
    char signature[8] = "XCLOCKS";
    Metric metrics[groups]{};
};

// The closure report precedes XCLOCKS. Each row belongs to one CPU.
// Count each intersecting CPU once per closure. Extending an existing
// ticket is a new closure, even if its initial owner set was empty.
struct Drain {
    u64 closures, contended, observed, close_tsc, max_close_tsc;
    u64 admission_busy, extensions;
};

struct DrainHeader {
    char signature[8] = "XCSCOPE";
    u32 row_bytes = sizeof(Drain);
    u32 cpu_count;
};

static_assert(sizeof(Drain) == 7 * sizeof(u64) && sizeof(DrainHeader) == 16);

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
void closed(u64 elapsed, unsigned observed, bool extending);
void admission_busy();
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

inline void closed(u64, unsigned, bool) {}

inline void admission_busy() {}

inline void dump() {}
#endif
} // namespace kernel::contention
