#include <xc/syscall.hpp>
#include <xc/thread.hpp>
#include <xc/objects.hpp>

namespace {
using namespace xc;
using Callback = void (*)();
extern "C" Callback __init_begin[], __init_end[], __fini_begin[], __fini_end[];
const abi::Startup *startup;

struct Cleanup {
    void (*function)(void *);
    void *argument;
};

Cleanup cleanup[64];
usize count;
Mutex cleanup_lock;
} // namespace

const abi::Startup &xc::environment() {
    return *startup;
}

extern "C" {
void *__dso_handle = &__dso_handle;

int __cxa_atexit(void (*fn)(void *), void *arg, void *) {
    LockGuard guard(cleanup_lock);
    if (count == sizeof(cleanup) / sizeof(Cleanup))
        return -1;
    cleanup[count++] = {fn, arg};
    return 0;
}

int __cxa_guard_acquire(u64 *guard) {
    auto *word = reinterpret_cast<u32 *>(guard);
    // The low byte is the ABI's initialized flag. Bit 8 marks the constructor.
    for (;;) {
        u32 expected = 0;
        if (__atomic_compare_exchange_n(word, &expected, 256, false, __ATOMIC_ACQUIRE,
                                        __ATOMIC_ACQUIRE))
            return 1;
        if (expected & 1)
            return 0;
        wait_word(*word, 256);
    }
}

void __cxa_guard_release(u64 *guard) {
    auto *word = reinterpret_cast<u32 *>(guard);
    __atomic_store_n(word, 1, __ATOMIC_RELEASE);
    wake_word(*word, ~usize{});
}

[[noreturn]] void __cxa_pure_virtual() {
    __builtin_trap();
}
}

int app_main(const xc::abi::Startup &);

extern "C" [[noreturn, gnu::section(".text.start")]] void _start(const xc::abi::Startup *info) {
    startup = info;
    for (auto *fn = __init_begin; fn != __init_end; ++fn)
        (*fn)();
    const int status = app_main(*info);
    while (count) {
        const auto action = cleanup[--count];
        action.function(action.argument);
    }
    for (auto *fn = __fini_end; fn != __fini_begin;)
        (*--fn)();
    exit_process(status);
}
