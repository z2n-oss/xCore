#include "platform.hpp"
#include "log.hpp"
#include "instructions.hpp"

namespace kernel {
// Emergency diagnostics use QEMU debugcon independently of user-mode drivers.
static void emergency(const char *text) {
    for (; *text; ++text)
        arch::out8(0xe9, *text);
}

void emit(const void *data, xc::usize bytes) {
    asm volatile("rep outsb" : "+S"(data), "+c"(bytes) : "d"(xc::u16(0xe9)) : "memory");
}

[[noreturn]] void panic(const char *reason) {
    arch::halt_others();
    emergency("\nPANIC: ");
    emergency(reason);
    emergency("\n");
    arch::halt();
}
} // namespace kernel
