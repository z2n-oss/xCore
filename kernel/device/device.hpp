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
    Handle io_lease{};
    u32 handles{};
    u64 interrupts{};

    bool idle() const { return !handles && !io.count && !io_lease && !interrupts; }
};

struct Device {
    abi::Resource range;
    unsigned line{};
    bool io_in_use{};
    usize refs{};

    void retain() { __atomic_fetch_add(&refs, 1, __ATOMIC_RELAXED); }

    [[nodiscard]] bool release() { return !__atomic_sub_fetch(&refs, 1, __ATOMIC_ACQ_REL); }
};

void initialize_devices(unsigned cpus);
[[nodiscard]] i64 control_pci(Process &process, arch::Frame &frame);
// An unclaimed delivery leaves a masked line for this CPU's next
// maintenance pass. It holds neither a process nor a handle reference.
[[nodiscard]] bool interrupt(unsigned line);
void retry_interrupt(unsigned line);
bool take_interrupt(Process &p, abi::Event &event);
void release_device(Device &device, Process &p, Handle handle);
} // namespace kernel
