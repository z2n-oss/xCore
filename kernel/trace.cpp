#include "trace.hpp"
#ifdef XCORE_PROFILE
namespace kernel::trace {
namespace {
constinit Buffer<65536> buffer;

void emit(const void *data, usize bytes) {
    asm volatile("rep outsb" : "+S"(data), "+c"(bytes) : "d"(u16(0xe9)) : "memory");
}
} // namespace

void append(Record record) {
    buffer.append(record);
}

void dump() {
    const auto [records, count, overflow] = buffer.snapshot();
    // Keep overflowing profiles distinguishable from complete recordings.
    Header header{"XCTRACE", sizeof(Record), count + unsigned(overflow)};
    emit(&header, sizeof(header));
    emit(records, count * sizeof(Record));
}
} // namespace kernel::trace
#endif
