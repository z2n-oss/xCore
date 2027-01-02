#include "../error.hpp"
#include "once.hpp"
#include <xc/thread.hpp>
#include <pthread.h>

namespace {
using namespace xc;

// Real time can be unavailable. Sample it only for a wait that may
// block and preserve errno across the C clock interface.
std::expected<Deadline, int> absolute(clockid_t clock, const timespec &target) {
    constexpr long second = 1'000'000'000;
    if (target.tv_nsec < 0 || target.tv_nsec >= second)
        return std::unexpected(EINVAL);
    __int128 nanoseconds = __int128(target.tv_sec) * second + target.tv_nsec;
    if (clock == CLOCK_REALTIME) {
        timespec now{};
        const auto saved = errno;
        const auto rc = clock_gettime(clock, &now);
        const auto code = errno;
        errno = saved;
        if (rc)
            return std::unexpected(code);
        nanoseconds += __int128(clock_ns()) - __int128(now.tv_sec) * second - now.tv_nsec;
    } else if (clock != CLOCK_MONOTONIC) {
        return std::unexpected(EINVAL);
    }
    if (nanoseconds <= 0)
        return Deadline::at_ns(0);
    return Deadline::at_ns(nanoseconds >= forever ? forever - 1 : u64(nanoseconds));
}

enum class Mode { wait, attempt, timed };

int lock(pthread_mutex_t &mutex, Mode mode, clockid_t clock = CLOCK_MONOTONIC,
         const timespec *until = nullptr) {
    const bool track = mutex.__type != PTHREAD_MUTEX_NORMAL;
    const auto self = track ? thread_id() : 0;
    if (track && __atomic_load_n(&mutex.__owner, __ATOMIC_RELAXED) == self) {
        if (mutex.__type == PTHREAD_MUTEX_ERRORCHECK)
            return mode == Mode::attempt ? EBUSY : EDEADLK;
        if (mutex.__depth == ~0u)
            return EAGAIN;
        ++mutex.__depth;
        return 0;
    }
    const detail::MutexWord word{mutex.__word};
    if (mode == Mode::wait) {
        word.lock();
    } else if (!word.try_lock()) {
        if (mode == Mode::attempt)
            return EBUSY;
        auto end = absolute(clock, *until);
        if (!end)
            return end.error();
        if (auto status = word.contend(*end); status != Status::ok)
            return libc::error(status);
    }
    if (track) {
        __atomic_store_n(&mutex.__owner, self, __ATOMIC_RELAXED);
        mutex.__depth = 1;
    }
    return 0;
}

int park(pthread_cond_t &condition, pthread_mutex_t &mutex, Deadline deadline) {
    if (mutex.__type == PTHREAD_MUTEX_RECURSIVE &&
        __atomic_load_n(&mutex.__owner, __ATOMIC_RELAXED) == thread_id() && mutex.__depth > 1)
        return EINVAL;
    const auto observed = __atomic_load_n(&condition.__sequence, __ATOMIC_ACQUIRE);
    if (const auto error = pthread_mutex_unlock(&mutex))
        return error;
    const auto status = wait_word_until(condition.__sequence, observed, deadline);
    if (const auto error = pthread_mutex_lock(&mutex))
        return error;
    return status == Status::conflict ? 0 : libc::error(status);
}

constexpr unsigned long busy = 1, waiting = 2, complete = ~0ul;

// Only initializers need a stack link. pthread_exit bypasses automatic
// destructors, so it must release even nested attempts before draining TLS.
struct Attempt {
    volatile unsigned long &flag;
    Attempt *outer;
};

constinit thread_local Attempt *pending;

u32 &wait_key(volatile unsigned long &flag) {
    // Native waits use the low word of the libc++ once state.
    return *reinterpret_cast<u32 *>(const_cast<unsigned long *>(&flag));
}

void finish_attempt(unsigned long state) {
    auto &flag = pending->flag;
    pending = pending->outer;
    if (__atomic_exchange_n(&flag, state, __ATOMIC_RELEASE) == waiting)
        wake_word(wait_key(flag), ~usize{});
}
} // namespace

void xc::libc::abandon_once() {
    while (pending)
        finish_attempt(0);
}

void xc::libc::call_once(volatile unsigned long &flag, void *argument, void (*run)(void *)) {
    for (;;) {
        auto state = __atomic_load_n(&flag, __ATOMIC_ACQUIRE);
        if (state == complete)
            return;
        if (!state && __atomic_compare_exchange_n(&flag, &state, busy, false, __ATOMIC_ACQUIRE,
                                                  __ATOMIC_RELAXED)) {
            Attempt attempt{flag, pending};
            pending = &attempt;
            ScopeExit rollback{[] { finish_attempt(0); }};
            run(argument);
            rollback.release();
            finish_attempt(complete);
            return;
        }
        if (state == busy && !__atomic_compare_exchange_n(&flag, &state, waiting, false,
                                                          __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            continue;
        if (state == waiting || state == busy)
            (void)wait_word(wait_key(flag), waiting);
    }
}

extern "C" {
int pthread_once(pthread_once_t *flag, void (*run)()) {
    libc::call_once(*flag, &run,
                    [](void *argument) { (*static_cast<decltype(run) *>(argument))(); });
    return 0;
}

int pthread_mutexattr_init(pthread_mutexattr_t *attr) noexcept {
    attr->__type = PTHREAD_MUTEX_DEFAULT;
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t *) noexcept {
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t *attr, int type) noexcept {
    if (type != PTHREAD_MUTEX_NORMAL && type != PTHREAD_MUTEX_RECURSIVE &&
        type != PTHREAD_MUTEX_ERRORCHECK)
        return EINVAL;
    attr->__type = type;
    return 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t *attr, int *type) noexcept {
    *type = attr->__type;
    return 0;
}

int pthread_mutex_init(pthread_mutex_t *mutex, const pthread_mutexattr_t *attr) noexcept {
    *mutex = {0, attr ? attr->__type : PTHREAD_MUTEX_DEFAULT, 0, 0};
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *mutex) noexcept {
    return __atomic_load_n(&mutex->__word, __ATOMIC_RELAXED) ? EBUSY : 0;
}

int pthread_mutex_lock(pthread_mutex_t *mutex) noexcept {
    return lock(*mutex, Mode::wait);
}

int pthread_mutex_trylock(pthread_mutex_t *mutex) noexcept {
    return lock(*mutex, Mode::attempt);
}

int pthread_mutex_timedlock(pthread_mutex_t *mutex, const timespec *until) noexcept {
    return pthread_mutex_clocklock(mutex, CLOCK_REALTIME, until);
}

int pthread_mutex_clocklock(pthread_mutex_t *mutex, clockid_t clock,
                            const timespec *until) noexcept {
    if (clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME)
        return EINVAL;
    return lock(*mutex, Mode::timed, clock, until);
}

int pthread_mutex_unlock(pthread_mutex_t *mutex) noexcept {
    if (mutex->__type != PTHREAD_MUTEX_NORMAL) {
        if (__atomic_load_n(&mutex->__owner, __ATOMIC_RELAXED) != thread_id())
            return EPERM;
        if (--mutex->__depth)
            return 0;
        __atomic_store_n(&mutex->__owner, 0, __ATOMIC_RELAXED);
    }
    detail::MutexWord{mutex->__word}.unlock();
    return 0;
}

int pthread_condattr_init(pthread_condattr_t *attr) noexcept {
    attr->__clock = CLOCK_REALTIME;
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t *) noexcept {
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t *attr, clockid_t clock) noexcept {
    if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC)
        return EINVAL;
    attr->__clock = clock;
    return 0;
}

int pthread_condattr_getclock(const pthread_condattr_t *attr, clockid_t *clock) noexcept {
    *clock = attr->__clock;
    return 0;
}

int pthread_cond_init(pthread_cond_t *condition, const pthread_condattr_t *attr) noexcept {
    *condition = {0, attr ? attr->__clock : CLOCK_REALTIME};
    return 0;
}

int pthread_cond_destroy(pthread_cond_t *) noexcept {
    return 0;
}

int pthread_cond_signal(pthread_cond_t *condition) noexcept {
    detail::notify(condition->__sequence, 1);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t *condition) noexcept {
    detail::notify(condition->__sequence, ~usize{});
    return 0;
}

int pthread_cond_wait(pthread_cond_t *condition, pthread_mutex_t *mutex) {
    return park(*condition, *mutex, {});
}

int pthread_cond_timedwait(pthread_cond_t *condition, pthread_mutex_t *mutex,
                           const timespec *until) {
    return pthread_cond_clockwait(condition, mutex, condition->__clock, until);
}

int pthread_cond_clockwait(pthread_cond_t *condition, pthread_mutex_t *mutex, clockid_t clock,
                           const timespec *until) {
    const auto deadline = absolute(clock, *until);
    return deadline ? park(*condition, *mutex, *deadline) : deadline.error();
}
}
