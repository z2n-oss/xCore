#include <xc/syscall.hpp>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <cfenv>
#include <mutex>
#include <thread>
#include <unistd.h>

// C++ workers install their libc++ key before entering application code.
// A pthread can construct a language TLS object before its first key.
namespace {
using namespace std::chrono_literals;
constexpr unsigned workers = 3;

bool fork_keys() {
    pthread_key_t key{};
    const auto parent = pthread_self();
    if (pthread_key_create(&key, nullptr) || pthread_setspecific(key, &parent))
        return false;
    auto pid = xc::fork_process();
    if (!pid)
        return false;
    if (!*pid) {
        const auto ok = !pthread_equal(parent, pthread_self()) &&
                        pthread_getspecific(key) == &parent &&
                        pthread_join(parent, nullptr) == ESRCH && pthread_detach(parent) == ESRCH &&
                        !pthread_key_delete(key);
        std::_Exit(ok ? 0 : 1);
    }
    const auto status = xc::wait_process(*pid);
    return status && status->vector == -1 && status->code == 0 &&
           pthread_getspecific(key) == &parent && !pthread_key_delete(key);
}

bool floating_environment() {
    std::fenv_t saved;
    if (std::fegetenv(&saved) || std::fesetround(FE_UPWARD) || std::feraiseexcept(FE_INVALID))
        return false;
    bool inherited{};
    std::thread worker([&] {
        std::this_thread::yield();
        inherited = std::fegetround() == FE_UPWARD && std::fetestexcept(FE_INVALID) &&
                    !std::fesetround(FE_DOWNWARD) && !std::feclearexcept(FE_ALL_EXCEPT);
    });
    worker.join();
    const bool retained = std::fegetround() == FE_UPWARD && std::fetestexcept(FE_INVALID);
    return !std::fesetenv(&saved) && retained && inherited;
}

bool ready_after_tls() {
    std::promise<int> promise;
    auto ready = promise.get_future();
    std::atomic<bool> released{};
    std::thread worker([&] {
        struct Local {
            std::atomic<bool> &done;
            ~Local() { done = true; }
        };
        [[maybe_unused]] thread_local Local local{released};
        promise.set_value_at_thread_exit(31);
    });
    const bool ok = ready.get() == 31 && released;
    worker.join();
    return ok;
}

struct Group {
    std::mutex guard;
    std::condition_variable changed;
    std::once_flag once;
    std::thread::id ids[workers]{};
    unsigned initialized{}, ready{};
    bool start{};
    std::atomic<unsigned> finished{};

    void work(unsigned index) {
        std::call_once(once, [&] { ++initialized; });
        if (initialized != 1)
            std::_Exit(1);

        struct Trace {
            Group &owner;

            ~Trace() { ++owner.finished; }
        };

        [[maybe_unused]] thread_local Trace trace{*this};
        std::unique_lock held(guard);
        if (index < workers)
            ids[index] = std::this_thread::get_id();
        ++ready;
        changed.notify_all();
        changed.wait(held, [&] { return start; });
        std::notify_all_at_thread_exit(changed, std::move(held));
    }
};
} // namespace

int main() {
    if (!std::thread::hardware_concurrency() || std::this_thread::get_id() == std::thread::id{})
        return 2;
    errno = 0;
    if (sysconf(_SC_NPROCESSORS_ONLN) != std::thread::hardware_concurrency() ||
        sysconf(_SC_PAGE_SIZE) != xc::page_size || errno || sysconf(-1) != -1 || errno != EINVAL)
        return 10;
    if (!floating_environment())
        return 14;
    if (!ready_after_tls())
        return 13;
    if (!fork_keys())
        return 9;
    std::recursive_mutex recursive;
    {
        const std::lock_guard guard(recursive);
        if (!recursive.try_lock())
            return 3;
        recursive.unlock();
    }
    Group group;
    try {
        std::call_once(group.once, [] { throw 17; });
        return 11;
    } catch (int value) {
        if (value != 17)
            return 12;
    }
    {
        std::unique_lock held(group.guard);
        if (group.changed.wait_for(held, 1ms, [] { return false; }) || !held.owns_lock())
            return 4;
    }
    std::thread threads[workers];
    for (unsigned i = 0; i < workers; ++i)
        threads[i] = std::thread(&Group::work, &group, i);
    pthread_t peer;
    if (pthread_create(
            &peer, nullptr,
            [](void *ptr) -> void * {
                static_cast<Group *>(ptr)->work(workers);
                return ptr;
            },
            &group))
        std::_Exit(5);
    {
        std::unique_lock held(group.guard);
        group.changed.wait(held, [&] { return group.ready == workers + 1; });
        for (unsigned i = 0; i < workers; ++i)
            if (!threads[i].joinable() || threads[i].get_id() != group.ids[i])
                std::_Exit(6);
        group.start = true;
        group.changed.notify_all();
        group.changed.wait(held, [&] { return group.finished == workers + 1; });
    }
    for (auto &worker : threads) {
        worker.join();
        if (worker.joinable() || worker.get_id() != std::thread::id{})
            std::_Exit(7);
    }
    void *result{};
    if (pthread_join(peer, &result) || result != &group)
        return 8;
    std::this_thread::sleep_for(1ns);
    return 45;
}
