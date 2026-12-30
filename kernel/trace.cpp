#include "trace.hpp"
#ifdef XCORE_PROFILE
namespace kernel::trace {
namespace {
constexpr u32 limit = 65536;
Record records[limit];
u32 used;

void emit(const void *data, usize bytes) {
    asm volatile("rep outsb" : "+S"(data), "+c"(bytes) : "d"(u16(0xe9)) : "memory");
}
} // namespace

void append(Record record) {
    const auto i = __atomic_fetch_add(&used, 1, __ATOMIC_RELAXED);
    if (i < limit)
        records[i] = record;
}

void dump() {
    Header header{"XCTRACE", sizeof(Record), used};
    emit(&header, sizeof(header));
    emit(records, min(used, limit) * sizeof(Record));
}
} // namespace kernel::trace
#endif
