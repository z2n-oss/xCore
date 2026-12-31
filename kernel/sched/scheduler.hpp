#pragma once
#include <xc/abi.hpp>

namespace kernel {
using namespace xc;

struct Thread;

void configure_scheduler(abi::Clock &clock);
void make_ready(Thread &thread);
void reconsider(Thread &thread);
} // namespace kernel
