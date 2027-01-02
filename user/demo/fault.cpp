#include <xc/syscall.hpp>
#include <xc/text.hpp>

using namespace xc;

int app_main(const abi::Startup &startup) {
    if (equal(startup.arguments(), "io")) {
        asm volatile("outb %%al, %%dx" ::"d"(u16(0x3f8)), "a"(u8('!')));
    } else if (equal(startup.arguments(), "page")) {
        asm volatile("movq (%0), %%rax" ::"r"(u64{0}) : "rax", "memory");
    } else if (equal(startup.arguments(), "text")) {
        asm volatile("movb $0, (%0)" ::"r"(&app_main) : "memory");
    } else if (equal(startup.arguments(), "clock")) {
        asm volatile("movq $0, (%0)" ::"r"(environment().clock_address) : "memory");
    } else if (equal(startup.arguments(), "info")) {
        asm volatile("movl $0, (%0)" ::"r"(&current_rings().completions->thread.id) : "memory");
    } else if (equal(startup.arguments(), "nx")) {
        u8 data = 0xc3;
        asm volatile("call *%0" ::"r"(&data) : "memory");
    } else {
        __builtin_trap();
    }
    return 1;
}
