#include "platform.hpp"
#include "log.hpp"
#include "instructions.hpp"

namespace kernel {
// Emergency diagnostics use QEMU debugcon independently of user-mode drivers.
void log(const char *text) {
    for (; *text; ++text)
        arch::out8(0xe9, *text);
}

void emit(const void *data, xc::usize bytes) {
    asm volatile("rep outsb" : "+S"(data), "+c"(bytes) : "d"(xc::u16(0xe9)) : "memory");
}

[[noreturn]] void panic(const char *reason) {
    arch::halt_others();
    log("\nPANIC: ");
    log(reason);
    log("\n");
    arch::halt();
}
} // namespace kernel
