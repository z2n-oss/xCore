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
