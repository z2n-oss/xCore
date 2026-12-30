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

void hex(xc::u64 number) {
    log("0x");
    for (int i = 60; i >= 0; i -= 4)
        arch::out8(0xe9, "0123456789abcdef"[(number >> i) & 15]);
}

[[noreturn]] void panic(const char *reason) {
    arch::halt_others();
    log("\nPANIC: ");
    log(reason);
    log("\n");
    arch::halt();
}
} // namespace kernel
