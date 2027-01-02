#include "runtime/crt.hpp"
#include "../error.hpp"
#include "once.hpp"
#include <xc/heap.hpp>
#include <xc/thread.hpp>
#include <pthread.h>
#ifdef __XC_LLVM_RUNTIMES
#include <fenv.h>
#endif
#include <sched.h>
#include <new>

namespace {
using namespace xc;

// Only the startup record crosses publication. The worker takes ownership
// before entering user code. The kernel owns its result and collection.
struct Start {
    void *(*entry)(void *);
    void *argument;
#ifdef __XC_LLVM_RUNTIMES
    fenv_t environment{};
#endif
};

[[noreturn]] i32 invoke_start(void *address) {
    const auto start = *static_cast<Start *>(address);
    free_bytes(address);
#ifdef __XC_LLVM_RUNTIMES
    // Inherit control modes and flags, never the parent's vector contents.
    (void)fesetenv(&start.environment);
#endif
    pthread_exit(start.entry(start.argument));
}

[[noreturn]] void enter(void *argument, abi::Submissions *sq, const abi::Completions *cq,
                        u64 storage) {
    detail::run_thread(invoke_start, argument, {sq, cq}, storage);
}

int collection_error(Status status) {
    switch (status) {
    case Status::invalid:
        return ESRCH;
    case Status::busy:
        return EINVAL;
    case Status::conflict:
        return EDEADLK;
    default:
        return libc::error(status);
    }
}
} // namespace

extern "C" {
int pthread_attr_init(pthread_attr_t *attr) noexcept {
    attr->__detach = PTHREAD_CREATE_JOINABLE;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t *) noexcept {
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t *attr, int state) noexcept {
    if (state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED)
        return EINVAL;
    attr->__detach = state;
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t *attr, int *state) noexcept {
    *state = attr->__detach;
    return 0;
}

int pthread_create(pthread_t *out, const pthread_attr_t *attr, void *(*entry)(void *),
                   void *argument) noexcept {
    if (!entry)
        return EINVAL;
    UniqueResource<void *, free_bytes> storage{allocate_bytes(sizeof(Start), alignof(Start))};
    if (!storage)
        return EAGAIN;
    auto *pair = ::new (storage.get()) Start{entry, argument};
#ifdef __XC_LLVM_RUNTIMES
    if (fegetenv(&pair->environment))
        return EAGAIN;
#endif
    const auto flags = attr && attr->__detach == PTHREAD_CREATE_DETACHED ? abi::thread_detached : 0;
    const auto id = detail::create_thread(detail::address(enter), detail::address(pair), 0, flags);
    if (id < 0)
        return id == i64(Status::no_memory) ? EAGAIN : libc::error(Status(id));
    (void)storage.release();
    *out = pthread_t(id);
    return 0;
}

pthread_t pthread_self() noexcept {
    return thread_id();
}

int pthread_equal(pthread_t first, pthread_t second) noexcept {
    return first == second;
}

int pthread_join(pthread_t thread, void **out) {
    if (thread == thread_id())
        return EDEADLK;
    auto result = join_thread(thread);
    if (!result)
        return collection_error(result.error());
    if (out)
        *out = reinterpret_cast<void *>(*result);
    return 0;
}

int pthread_detach(pthread_t thread) noexcept {
    return collection_error(detach_thread(thread));
}

[[noreturn]] void pthread_exit(void *value) {
    libc::abandon_once();
    crt::finish_thread(reinterpret_cast<u64>(value));
}

int sched_yield() noexcept {
    yield();
    return 0;
}
}
