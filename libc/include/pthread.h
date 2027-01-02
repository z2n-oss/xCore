#pragma once
#include <stdint.h>
#include <time.h>
#include <xc/cdefs.h>

typedef uint64_t pthread_t;
typedef struct XcThreadKey *pthread_key_t;
typedef unsigned long pthread_once_t;

typedef struct {
    uint32_t __state;
} pthread_rwlock_t;

typedef struct {
    int __reserved;
} pthread_rwlockattr_t;

#define PTHREAD_RWLOCK_INITIALIZER {0}

typedef struct {
    int __detach;
} pthread_attr_t;

typedef struct {
    int __type;
} pthread_mutexattr_t;

typedef struct {
    uint32_t __word;
    int __type;
    pthread_t __owner;
    unsigned __depth;
} pthread_mutex_t;

typedef struct {
    clockid_t __clock;
} pthread_condattr_t;

typedef struct {
    uint32_t __sequence;
    clockid_t __clock;
} pthread_cond_t;

#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1
#define PTHREAD_MUTEX_NORMAL 0
#define PTHREAD_MUTEX_DEFAULT PTHREAD_MUTEX_NORMAL
#define PTHREAD_MUTEX_ERRORCHECK 1
#define PTHREAD_MUTEX_RECURSIVE 2
#define PTHREAD_MUTEX_INITIALIZER {0, PTHREAD_MUTEX_DEFAULT, 0, 0}
#define PTHREAD_COND_INITIALIZER {0, CLOCK_REALTIME}
#define PTHREAD_ONCE_INIT 0UL
#define PTHREAD_DESTRUCTOR_ITERATIONS 4

__XC_BEGIN_DECLS
int pthread_attr_init(pthread_attr_t *) __XC_NOEXCEPT;
int pthread_attr_destroy(pthread_attr_t *) __XC_NOEXCEPT;
int pthread_attr_setdetachstate(pthread_attr_t *, int) __XC_NOEXCEPT;
int pthread_attr_getdetachstate(const pthread_attr_t *, int *) __XC_NOEXCEPT;
int pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) __XC_NOEXCEPT;
pthread_t pthread_self(void) __XC_NOEXCEPT;
int pthread_equal(pthread_t, pthread_t) __XC_NOEXCEPT;
int pthread_join(pthread_t, void **);
int pthread_detach(pthread_t) __XC_NOEXCEPT;
__XC_NORETURN void pthread_exit(void *);

int pthread_key_create(pthread_key_t *, void (*)(void *)) __XC_NOEXCEPT;
int pthread_key_delete(pthread_key_t) __XC_NOEXCEPT;
void *pthread_getspecific(pthread_key_t) __XC_NOEXCEPT;
int pthread_setspecific(pthread_key_t, const void *) __XC_NOEXCEPT;
int pthread_once(pthread_once_t *, void (*)(void));

int pthread_rwlock_init(pthread_rwlock_t *, const pthread_rwlockattr_t *) __XC_NOEXCEPT;
int pthread_rwlock_destroy(pthread_rwlock_t *) __XC_NOEXCEPT;
int pthread_rwlock_rdlock(pthread_rwlock_t *) __XC_NOEXCEPT;
int pthread_rwlock_wrlock(pthread_rwlock_t *) __XC_NOEXCEPT;
int pthread_rwlock_tryrdlock(pthread_rwlock_t *) __XC_NOEXCEPT;
int pthread_rwlock_trywrlock(pthread_rwlock_t *) __XC_NOEXCEPT;
int pthread_rwlock_unlock(pthread_rwlock_t *) __XC_NOEXCEPT;

int pthread_mutexattr_init(pthread_mutexattr_t *) __XC_NOEXCEPT;
int pthread_mutexattr_destroy(pthread_mutexattr_t *) __XC_NOEXCEPT;
int pthread_mutexattr_settype(pthread_mutexattr_t *, int) __XC_NOEXCEPT;
int pthread_mutexattr_gettype(const pthread_mutexattr_t *, int *) __XC_NOEXCEPT;
int pthread_mutex_init(pthread_mutex_t *, const pthread_mutexattr_t *) __XC_NOEXCEPT;
int pthread_mutex_destroy(pthread_mutex_t *) __XC_NOEXCEPT;
int pthread_mutex_lock(pthread_mutex_t *) __XC_NOEXCEPT;
int pthread_mutex_trylock(pthread_mutex_t *) __XC_NOEXCEPT;
int pthread_mutex_timedlock(pthread_mutex_t *, const struct timespec *) __XC_NOEXCEPT;
int pthread_mutex_clocklock(pthread_mutex_t *, clockid_t, const struct timespec *) __XC_NOEXCEPT;
int pthread_mutex_unlock(pthread_mutex_t *) __XC_NOEXCEPT;

int pthread_condattr_init(pthread_condattr_t *) __XC_NOEXCEPT;
int pthread_condattr_destroy(pthread_condattr_t *) __XC_NOEXCEPT;
int pthread_condattr_setclock(pthread_condattr_t *, clockid_t) __XC_NOEXCEPT;
int pthread_condattr_getclock(const pthread_condattr_t *, clockid_t *) __XC_NOEXCEPT;
int pthread_cond_init(pthread_cond_t *, const pthread_condattr_t *) __XC_NOEXCEPT;
int pthread_cond_destroy(pthread_cond_t *) __XC_NOEXCEPT;
int pthread_cond_signal(pthread_cond_t *) __XC_NOEXCEPT;
int pthread_cond_broadcast(pthread_cond_t *) __XC_NOEXCEPT;
int pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
int pthread_cond_timedwait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
int pthread_cond_clockwait(pthread_cond_t *, pthread_mutex_t *, clockid_t, const struct timespec *);
__XC_END_DECLS
