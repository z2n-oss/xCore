#include "client/console.hpp"

int app_main(const xc::abi::Startup &self) {
    if (xc::equal(self.args, "ready"))
        services::line("spin ready to interrupt");
    for (;;)
        asm volatile("pause" ::: "memory");
}
