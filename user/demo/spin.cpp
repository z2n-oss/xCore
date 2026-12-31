#include <xc/syscall.hpp>

int app_main(const xc::abi::Startup &) {
    for (;;)
        asm volatile("pause" ::: "memory");
}
