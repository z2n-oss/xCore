#include "runtime/crt.hpp"
#include <stdlib.h>
#include <unistd.h>

namespace {
char *empty_environment[] = {nullptr};

void run_callback(void *value) {
    reinterpret_cast<void (*)()>(value)();
}
} // namespace

extern "C" {
extern void *__dso_handle;
int __cxa_atexit(void (*callback)(void *), void *argument, void *dso);

char **environ = empty_environment;

char *getenv(const char *name) noexcept {
    if (!*name)
        return nullptr;
    for (auto **item = environ; *item; ++item) {
        size_t i{};
        while (name[i] && name[i] != '=' && name[i] == (*item)[i])
            ++i;
        if (!name[i] && (*item)[i] == '=')
            return *item + i + 1;
    }
    return nullptr;
}

int atexit(void (*callback)()) noexcept {
    return __cxa_atexit(run_callback, reinterpret_cast<void *>(callback), __dso_handle);
}

[[noreturn]] void exit(int status) noexcept {
    xc::crt::finish(status);
}

[[noreturn]] void _Exit(int status) noexcept {
    xc::exit_process(status);
}

[[noreturn]] void _exit(int status) noexcept {
    _Exit(status);
}

[[noreturn]] void abort() noexcept {
    __builtin_trap();
}
}
