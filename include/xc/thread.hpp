#pragma once
#include <xc/syscall.hpp>
#include <xc/ownership.hpp>

namespace xc {
inline Status wait_word(u32 &word, u32 expected, u64 timeout = forever) {
    return Status(detail::invoke(abi::Call::wait_word, detail::address(&word), expected, timeout));
}

inline i64 wake_word(u32 &word, usize count = 1) {
    return detail::invoke(abi::Call::wake_word, detail::address(&word), count);
}

class Mutex {
    u32 state_{};

  public:
    Mutex() = default;
    Mutex(const Mutex &) = delete;
    Mutex &operator=(const Mutex &) = delete;

    bool try_lock() {
        u32 expected = 0;
        return __atomic_compare_exchange_n(&state_, &expected, 1, false, __ATOMIC_ACQUIRE,
                                           __ATOMIC_RELAXED);
    }

    void lock() {
        if (try_lock())
            return;
        while (__atomic_exchange_n(&state_, 2, __ATOMIC_ACQUIRE) != 0)
            wait_word(state_, 2);
    }

    void unlock() {
        if (__atomic_exchange_n(&state_, 0, __ATOMIC_RELEASE) == 2)
            wake_word(state_);
    }
};

class [[nodiscard]] LockGuard {
    friend class ConditionVariable;
    Mutex &mutex_;

    void park(u32 &sequence, u32 observed) {
        mutex_.unlock();
        ScopeExit reacquire{[this] { mutex_.lock(); }};
        (void)wait_word(sequence, observed);
    }

  public:
    explicit LockGuard(Mutex &mutex) : mutex_(mutex) { mutex_.lock(); }

    LockGuard(const LockGuard &) = delete;
    LockGuard &operator=(const LockGuard &) = delete;

    ~LockGuard() { mutex_.unlock(); }
};

class ConditionVariable {
    u32 sequence_{};

    void notify(usize count) {
        __atomic_fetch_add(&sequence_, 1, __ATOMIC_RELEASE);
        wake_word(sequence_, count);
    }

  public:
    ConditionVariable() = default;
    ConditionVariable(const ConditionVariable &) = delete;
    ConditionVariable &operator=(const ConditionVariable &) = delete;

    void notify_one() { notify(1); }

    void notify_all() { notify(~usize{}); }

    template <class Predicate> void wait(LockGuard &locked, Predicate ready) {
        while (!ready()) {
            locked.park(sequence_, __atomic_load_n(&sequence_, __ATOMIC_ACQUIRE));
        }
    }
};

inline u64 affinity(u32 id = 0) {
    if (!id)
        return __atomic_load_n(&current_rings().completions->thread.affinity, __ATOMIC_ACQUIRE);
    return detail::invoke(abi::Call::affinity, id, 0);
}

inline Status set_affinity(u64 mask, u32 id = 0) {
    if (!mask)
        return Status::invalid;
    return as_status(detail::invoke(abi::Call::affinity, id, mask));
}

class Thread {
  public:
    using Entry = i32 (*)(void *);

  private:
    Entry entry_{};
    void *argument_{};
    u32 id_{};

    [[noreturn]] static void trampoline(Thread *self, abi::Submissions *sq,
                                        const abi::Completions *cq) {
        detail::run_thread(self->entry_, self->argument_, {sq, cq});
    }

  public:
    Thread() = default;
    Thread(const Thread &) = delete ("a thread owns its join operation");
    Thread &operator=(const Thread &) = delete ("a thread owns its join operation");

    ~Thread() {
        if (id_)
            (void)join();
    }

    [[nodiscard]] Status start(Entry entry, void *argument = nullptr, u64 mask = 0) {
        if (!entry || id_)
            return Status::invalid;
        entry_ = entry;
        argument_ = argument;
        auto id = detail::invoke(abi::Call::thread_create, detail::address(trampoline),
                                 detail::address(this), mask ? mask : affinity());
        if (id > 0)
            id_ = id;
        return as_status(id);
    }

    [[nodiscard]] Result<i32> join() {
        if (!id_)
            return std::unexpected(Status::invalid);
        i64 rc = detail::invoke(abi::Call::join, id_);
        if (rc >= 0)
            id_ = 0;
        return decode_value(rc).transform([](u64 value) { return i32(value); });
    }

    u32 id() const { return id_; }
};
} // namespace xc
