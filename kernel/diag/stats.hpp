#pragma once
#include <xc/abi.hpp>

namespace kernel {
using namespace xc;

extern abi::Statistics stats;
u32 peak_users();
void read_cpu_stats(abi::Statistics &out);
abi::Statistics collect_stats();
} // namespace kernel
