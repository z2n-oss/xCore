#pragma once
#include <xc/abi.hpp>

namespace kernel {
using namespace xc;

struct Process;

struct Device {
    abi::Resource range;
    u32 refs;
    Process *owner;
    Handle lease;
};

void interrupt(unsigned line);
bool take_interrupt(Process &p, abi::Event &event);
void release_device(Device &device, Process &p, Handle handle);
} // namespace kernel
