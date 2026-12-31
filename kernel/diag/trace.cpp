#include "trace.hpp"
#ifdef XCORE_PROFILE
#include "log.hpp"

namespace kernel::trace {
namespace {
constinit Buffer<65536> buffer;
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
