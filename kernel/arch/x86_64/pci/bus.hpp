#pragma once
#include <xc/boot/protocol.hpp>
#include <xc/result.hpp>

namespace kernel::vm {
struct Region;
}

namespace kernel::arch {
struct Topology;

namespace pci {
using namespace xc;
struct Function;

void discover(const boot::Info &info, const Topology &topology);
Result<Function *> select(u32 identity);
Status enable(Function &function, unsigned line, u64 &remaining_ns);
void reset(Function &function, unsigned line);
void route(Function &function, bool enabled);
Result<u64> map(Function &function, unsigned line, vm::Region &memory);
Result<u64> access(Function &function, u64 bar, u64 offset, u64 width, bool write, u64 value);
Result<u32> config(Function &function, u64 offset, u64 width);
} // namespace pci
} // namespace kernel::arch
