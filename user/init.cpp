#include <xc/thread.hpp>
#include <xc/objects.hpp>
#include <xc/events.hpp>

using namespace xc;

int app_main(const abi::Startup &self) {
    if (statistics().cpus != 2 || !self.pid)
        __builtin_trap();
    Thread other;
    if (other.start([](void *) { return i32(cpu()); }, nullptr, 2) != Status::ok)
        __builtin_trap();
    auto joined = other.join();
    if (!joined || joined.value != 1)
        __builtin_trap();
    detail::invoke(abi::Call::shutdown);
    return 0;
}
