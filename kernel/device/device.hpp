#pragma once
#include "arch/x86_64/platform.hpp"
#include <xc/abi.hpp>

namespace kernel {
using namespace xc;

struct Process;
class TaskGuard;

// Handles pin the devices. The exclusive lease also owns the active I/O
// range and any masked interrupt awaiting delivery to this process.
struct DeviceState {
    arch::IoRange io{};
    u32 handles{};
    u32 interrupts{};

    bool idle() const { return !handles && !io.count && !interrupts; }
};

struct Device {
    abi::Resource range;
    usize refs;
    Process *owner;
    Handle lease;
};

void interrupt(unsigned line, TaskGuard &state);
bool take_interrupt(Process &p, abi::Event &event);
void release_device(Device &device, Process &p, Handle handle);
} // namespace kernel
