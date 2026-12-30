#include "arch/x86_64/platform.hpp"
#include "arch/x86_64/instructions.hpp"
#include "log.hpp"

namespace kernel {
[[noreturn]] void enter_scheduler() {
    arch::idle();
}

extern "C" [[noreturn]] void handle_trap(arch::Frame *frame) {
    if (frame->vector == arch::timer_vector) {
        static unsigned count[arch::max_cpus];
        if (!count[arch::cpu()]++)
            arch::out8(0xe9, '0' + arch::cpu());
        arch::end_interrupt();
        arch::idle();
    }
    hex(frame->vector);
    hex(frame->rip);
    panic("unexpected interrupt");
}
} // namespace kernel
