#include <xc/thread.hpp>
#include <errno.h>
#include <pthread.h>

namespace {
using namespace xc;
constexpr u32 writer = 1u << 31, waiting = 1u << 30, readers = waiting - 1;

// Reader preference permits recursive read locks. The waiting bit is
// sticky until the last owner drops the lock and wakes the contenders.
int acquire(pthread_rwlock_t &lock, bool exclusive, bool attempt) {
    auto &state = lock.__state;
    auto value = __atomic_load_n(&state, __ATOMIC_RELAXED);
    for (;;) {
        if (exclusive ? !value : !(value & writer)) {
            if ((value & readers) == readers)
                return EAGAIN;
            const auto next = exclusive ? writer : value + 1;
            if (__atomic_compare_exchange_n(&state, &value, next, false, __ATOMIC_ACQUIRE,
                                            __ATOMIC_RELAXED))
                return 0;
            continue;
        }
        if (attempt)
            return EBUSY;
        if (!(value & waiting) &&
            !__atomic_compare_exchange_n(&state, &value, value | waiting, false, __ATOMIC_RELAXED,
                                         __ATOMIC_RELAXED))
            continue;
        (void)wait_word(state, value | waiting);
        value = __atomic_load_n(&state, __ATOMIC_RELAXED);
    }
}
} // namespace

extern "C" {
int pthread_rwlock_init(pthread_rwlock_t *lock, const pthread_rwlockattr_t *attr) noexcept {
    if (attr)
        return ENOTSUP;
    *lock = PTHREAD_RWLOCK_INITIALIZER;
    return 0;
}

int pthread_rwlock_destroy(pthread_rwlock_t *lock) noexcept {
    return __atomic_load_n(&lock->__state, __ATOMIC_RELAXED) ? EBUSY : 0;
}

int pthread_rwlock_rdlock(pthread_rwlock_t *lock) noexcept {
    return acquire(*lock, false, false);
}

int pthread_rwlock_wrlock(pthread_rwlock_t *lock) noexcept {
    return acquire(*lock, true, false);
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t *lock) noexcept {
    return acquire(*lock, false, true);
}

int pthread_rwlock_trywrlock(pthread_rwlock_t *lock) noexcept {
    return acquire(*lock, true, true);
}

int pthread_rwlock_unlock(pthread_rwlock_t *lock) noexcept {
    auto &state = lock->__state;
    auto value = __atomic_load_n(&state, __ATOMIC_RELAXED);
    for (;;) {
        if (!value)
            return EPERM;
        const auto next = (value & readers) > 1 ? value - 1 : 0;
        if (__atomic_compare_exchange_n(&state, &value, next, false, __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED)) {
            if (!next && (value & waiting))
                (void)wake_word(state, ~usize{});
            return 0;
        }
    }
}
}
