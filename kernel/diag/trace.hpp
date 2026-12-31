#pragma once
#include <xc/base.hpp>

// Only the profiling kernel contains storage or emits records.
namespace kernel::trace {
using namespace xc;
enum class Op : u32 {
    open,
    close,
    lookup,
    lower,
    gap,
    insert,
    erase,
    resize,
    schedule,
    handle,
    page
};

struct Record {
    Op op;
    u32 source;
    u64 a, b, c, d;
};

struct Header {
    char signature[8];
    u32 size;
    u32 count;
};

// Writers reserve disjoint slots. Publication is independent of the
// scheduler lock, as VM operations can record on different CPUs at once.
template <u32 Capacity> class Buffer {
    Record records_[Capacity]{};
    bool ready_[Capacity]{};
    u64 reserved_{};

  public:
    void append(Record record) {
        const auto slot = __atomic_fetch_add(&reserved_, 1, __ATOMIC_RELAXED);
        if (slot >= Capacity)
            return;
        records_[slot] = record;
        __atomic_store_n(&ready_[slot], true, __ATOMIC_RELEASE);
    }

    struct Snapshot {
        const Record *data;
        u32 count;
        bool overflow;
    };

    Snapshot snapshot() const {
        const auto total = __atomic_load_n(&reserved_, __ATOMIC_RELAXED);
        const auto count = u32(min(total, Capacity));
        // A reserved slot has a bounded copy left with no intervening
        // locks or scheduling points. Once published it is immutable.
        for (u32 i = 0; i < count; ++i)
            while (!__atomic_load_n(&ready_[i], __ATOMIC_ACQUIRE))
                __builtin_ia32_pause();
        return {records_, count, total > Capacity};
    }
};

#ifdef XCORE_PROFILE
void append(Record record);
void dump();

inline void record(Op op, u64 root, u64 a = 0, u64 b = 0, u64 c = 0, u64 d = 0) {
    append({op, u32(root / page_size), a, b, c, d});
}
#else
inline void record(Op, u64, u64 = 0, u64 = 0, u64 = 0, u64 = 0) {}

inline void dump() {}
#endif
} // namespace kernel::trace
