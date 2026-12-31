#include "client/console.hpp"
#include "protocol/echo.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;
unsigned trace;
thread_local int own_tls = 12;

extern "C" {
int combine(int input);
extern int *seed_pointer;
[[gnu::weak]] int optional_extension();
int __cxa_atexit(void (*fn)(void *), void *, void *);
int __cxa_thread_atexit(void (*fn)(void *), void *, void *);

void trace_step(unsigned step) {
    trace = 10 * trace + step;
    if (step == 7)
        line(trace == 1234567 ? "DYNAMIC FINI PASS" : "DYNAMIC FINI FAIL");
}
}

struct Lifetime {
    Lifetime() { trace_step(3); }

    ~Lifetime() { trace_step(4); }
};

Lifetime lifetime;

[[gnu::destructor]] void finish() {
    trace_step(5);
    auto late = [](void *) {
        if (trace == 1234567 && own_tls == 13 && __cxa_atexit([](void *) {}, nullptr, nullptr))
            line("DYNAMIC LATE TLS PASS");
    };
    if (!__cxa_atexit(late, nullptr, nullptr) || __cxa_thread_atexit(late, nullptr, nullptr))
        trace = 0;
}

int (*volatile linked_call)(int) = combine;

i32 other_thread(void *) {
    if (own_tls != 12 || linked_call(1) != 65 || linked_call(1) != 67)
        return 1;
    own_tls = 20;
    return request(service(Slot::echo), message(EchoOp::ping)).status == Status::ok ? 0 : 2;
}
} // namespace

int app_main(const abi::Startup &info) {
    if (!info.interpreter_bias || !info.load_bias || trace != 123 || optional_extension ||
        *seed_pointer != 31 || combine(1) != 65)
        return 1;
    const auto code = align_down(detail::address(combine));
    if (protect_range(code, page_size, Access::read_write) != Status::denied)
        return 2;
    Thread other;
    own_tls = 13;
    if (other.start(other_thread, nullptr, 2) != Status::ok)
        return 3;
    auto status = other.join();
    if (!status || *status || combine(1) != 67 || own_tls != 13)
        return 4;
    line("DYNAMIC PASS dependencies symbols relocation TLS constructors");
    return 0;
}
