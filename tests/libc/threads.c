#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr))                                                                               \
            _Exit(1000 + __LINE__);                                                                \
    } while (0)

enum { workers = 5 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_key_t key, deleted;
static pthread_t seen[workers];
static unsigned started, initialized;
static bool released;
static atomic_uint callbacks;
static thread_local unsigned local;

static void init(void) {
    ++initialized;
}

static void forbidden(void *unused) {
    (void)unused;
    _Exit(90);
}

static void destructor(void *value) {
    CHECK(!pthread_getspecific(key) && value == &local);
    atomic_fetch_add(&callbacks, 1);
    CHECK(!pthread_setspecific(key, value));
}

static void *work(void *index) {
    const unsigned lane = (unsigned)(uintptr_t)index;
    CHECK(errno == 0 && !local && !pthread_getspecific(key));
    errno = EAGAIN;
    local = lane + 1;
    seen[lane] = pthread_self();
    CHECK(!pthread_setspecific(key, &local) && !pthread_setspecific(deleted, &local));
    CHECK(!pthread_once(&once, init) && initialized == 1);
    CHECK(!pthread_mutex_lock(&lock));
    ++started;
    CHECK(!pthread_cond_broadcast(&changed));
    while (!released)
        CHECK(!pthread_cond_wait(&changed, &lock));
    CHECK(!pthread_mutex_unlock(&lock));
    CHECK(errno == EAGAIN && local == lane + 1 && pthread_getspecific(key) == &local);
    if (lane % 2)
        pthread_exit((void *)(UINTPTR_MAX - lane));
    return (void *)(UINTPTR_MAX - lane);
}

static void launch_group(void) {
    pthread_t ids[workers];
    CHECK(!pthread_key_create(&key, destructor) && !pthread_key_create(&deleted, forbidden));
    for (uintptr_t i = 0; i < workers; ++i)
        CHECK(!pthread_create(&ids[i], nullptr, work, (void *)i));
    CHECK(!pthread_mutex_lock(&lock));
    while (started != workers)
        CHECK(!pthread_cond_wait(&changed, &lock));
    CHECK(!pthread_key_delete(deleted));
    released = true;
    CHECK(!pthread_cond_broadcast(&changed) && !pthread_mutex_unlock(&lock));
    for (unsigned i = 0; i < workers; ++i) {
        void *value = nullptr;
        CHECK(!pthread_join(ids[i], &value) && pthread_equal(ids[i], seen[i]));
        CHECK((uintptr_t)value == UINTPTR_MAX - i);
        CHECK(pthread_join(ids[i], nullptr) == ESRCH && pthread_detach(ids[i]) == ESRCH);
    }
    CHECK(callbacks == workers * PTHREAD_DESTRUCTOR_ITERATIONS && !local &&
          !pthread_getspecific(key));
    CHECK(!pthread_key_delete(key));
}

static pthread_once_t outer = PTHREAD_ONCE_INIT, inner = PTHREAD_ONCE_INIT;
static unsigned attempts;

static void interrupt(void) {
    if (++attempts == 1)
        pthread_exit(&attempts);
}

static void initialize(void) {
    CHECK(!pthread_once(&inner, interrupt));
}

static void *attempt(void *unused) {
    (void)unused;
    CHECK(!pthread_once(&outer, initialize));
    return nullptr;
}

static void retry_once(void) {
    pthread_t worker;
    void *value;
    CHECK(!pthread_create(&worker, nullptr, attempt, nullptr));
    CHECK(!pthread_join(worker, &value) && value == &attempts);
    CHECK(!pthread_once(&outer, initialize) && attempts == 2);
}

static pthread_rwlock_t read_write = PTHREAD_RWLOCK_INITIALIZER;
static atomic_bool writer_started;

static void *writer(void *arg) {
    CHECK(pthread_rwlock_trywrlock(&read_write) == EBUSY);
    writer_started = true;
    CHECK(!pthread_rwlock_wrlock(&read_write));
    *(int *)arg = 17;
    CHECK(!pthread_rwlock_unlock(&read_write));
    return nullptr;
}

static void readers(void) {
    int shared = 0;
    pthread_t peer;
    CHECK(!pthread_rwlock_rdlock(&read_write) && !pthread_rwlock_tryrdlock(&read_write));
    CHECK(!pthread_create(&peer, nullptr, writer, &shared));
    while (!writer_started)
        sched_yield();
    CHECK(!pthread_rwlock_unlock(&read_write) && shared == 0);
    CHECK(!pthread_rwlock_unlock(&read_write));
    CHECK(!pthread_join(peer, nullptr) && shared == 17);
    CHECK(!pthread_rwlock_trywrlock(&read_write));
    CHECK(pthread_rwlock_tryrdlock(&read_write) == EBUSY);
    CHECK(!pthread_rwlock_unlock(&read_write) && !pthread_rwlock_destroy(&read_write));
}

static void synchronization(void) {
    struct timespec now;
    CHECK(!clock_gettime(CLOCK_MONOTONIC, &now));
    CHECK(!pthread_mutex_lock(&lock) && pthread_mutex_trylock(&lock) == EBUSY);
    CHECK(pthread_mutex_clocklock(&lock, CLOCK_MONOTONIC, &now) == ETIMEDOUT);
    pthread_condattr_t attr;
    pthread_cond_t condition;
    CHECK(!pthread_condattr_init(&attr) && !pthread_condattr_setclock(&attr, CLOCK_MONOTONIC));
    CHECK(!pthread_cond_init(&condition, &attr) && !pthread_condattr_destroy(&attr));
    CHECK(pthread_cond_timedwait(&condition, &lock, &now) == ETIMEDOUT);
    CHECK(pthread_mutex_trylock(&lock) == EBUSY);
    const struct timespec epoch = {0};
    const int status = pthread_cond_timedwait(&changed, &lock, &epoch);
    CHECK((status == ETIMEDOUT || status == ENODEV) && errno == EDOM);
    now.tv_nsec = 1000000000L;
    CHECK(pthread_cond_clockwait(&condition, &lock, CLOCK_REALTIME, &now) == EINVAL);
    CHECK(!pthread_mutex_unlock(&lock) && !pthread_cond_destroy(&condition));

    pthread_mutexattr_t options;
    pthread_mutex_t mutex;
    CHECK(!pthread_mutexattr_init(&options));
    CHECK(!pthread_mutexattr_settype(&options, PTHREAD_MUTEX_ERRORCHECK));
    CHECK(!pthread_mutex_init(&mutex, &options) && !pthread_mutex_lock(&mutex));
    CHECK(pthread_mutex_lock(&mutex) == EDEADLK && !pthread_mutex_unlock(&mutex));
    CHECK(pthread_mutex_unlock(&mutex) == EPERM && !pthread_mutex_destroy(&mutex));
    CHECK(!pthread_mutexattr_settype(&options, PTHREAD_MUTEX_RECURSIVE));
    CHECK(!pthread_mutex_init(&mutex, &options) && !pthread_mutex_lock(&mutex));
    CHECK(!pthread_mutex_trylock(&mutex) && !pthread_mutex_unlock(&mutex));
    CHECK(pthread_mutex_destroy(&mutex) == EBUSY && !pthread_mutex_unlock(&mutex));
    CHECK(!pthread_mutex_destroy(&mutex) && !pthread_mutexattr_destroy(&options));
}

static pthread_t primary;
static bool collected;

static void finalize(void) {
    // Distinguish running finalizers on the last worker from raw status 0.
    CHECK(collected && !pthread_equal(primary, pthread_self()));
    _Exit(46);
}

static void *leave(void *join_primary) {
    CHECK(!pthread_mutex_lock(&lock));
    while (!released)
        CHECK(!pthread_cond_wait(&changed, &lock));
    CHECK(!pthread_mutex_unlock(&lock));
    if (join_primary) {
        void *value;
        CHECK(!pthread_join(primary, &value) && value == (void *)UINTPTR_MAX);
        collected = true;
    }
    return (void *)UINTPTR_MAX;
}

static void release(void *unused) {
    (void)unused;
    CHECK(!pthread_mutex_lock(&lock));
    released = true;
    CHECK(!pthread_cond_broadcast(&changed) && !pthread_mutex_unlock(&lock));
}

static void detached(bool at_exit) {
    pthread_attr_t options;
    pthread_t id;
    released = false;
    CHECK(!pthread_attr_init(&options));
    if (at_exit) {
        primary = pthread_self();
        CHECK(!atexit(finalize));
        CHECK(!pthread_attr_setdetachstate(&options, PTHREAD_CREATE_DETACHED));
    }
    CHECK(!pthread_create(&id, &options, leave, at_exit ? &primary : nullptr));
    CHECK(!pthread_attr_destroy(&options));
    if (!at_exit)
        CHECK(!pthread_detach(id));
    CHECK(pthread_detach(id) == EINVAL && pthread_join(id, nullptr) == EINVAL);
    if (at_exit) {
        CHECK(!pthread_key_create(&key, release) && !pthread_setspecific(key, &key));
        pthread_exit((void *)UINTPTR_MAX);
    }
    release(nullptr);
    while (pthread_join(id, nullptr) == EINVAL)
        sched_yield();
    CHECK(pthread_join(id, nullptr) == ESRCH);
}

int main(int argc, char **argv) {
    if (argc > 1 && argv[1][0] == 's')
        pthread_exit((void *)UINTPTR_MAX);
    errno = EDOM;
    CHECK(pthread_join(pthread_self(), nullptr) == EDEADLK);
    if (argc > 1)
        detached(true);
    synchronization();
    readers();
    retry_once();
    launch_group();
    detached(false);
    return errno == EDOM ? 44 : 1;
}
