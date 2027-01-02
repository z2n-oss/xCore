#pragma once
#include <xc/syscall.hpp>
#include <xc/ownership.hpp>

namespace xc {
inline Status wait_word_until(u32 &word, u32 expected, Deadline deadline) {
    return Status(detail::invoke(abi::Call::wait_word, detail::address(&word), expected,
                                 deadline.absolute_ns()));
}

inline Status wait_word(u32 &word, u32 expected, u64 timeout = forever) {
    return Status(detail::invoke(abi::Call::wait_word_for, detail::address(&word), expected,
                                 monotonic::milliseconds(timeout)));
}

inline i64 wake_word(u32 &word, usize count = 1) {
    return detail::invoke(abi::Call::wake_word, detail::address(&word), count);
}

namespace detail {
// The C and C++ interfaces can store the synchronization word directly.
struct MutexWord {
    u32 &state;

    bool try_lock() const {
        u32 expected = 0;
        return __atomic_compare_exchange_n(&state, &expected, 1, false, __ATOMIC_ACQUIRE,
                                           __ATOMIC_RELAXED);
    }

    [[nodiscard]] Status contend(Deadline deadline = {}) const {
        while (__atomic_exchange_n(&state, 2, __ATOMIC_ACQUIRE) != 0) {
            const auto status = wait_word_until(state, 2, deadline);
            if (status != Status::ok && status != Status::conflict)
                return status;
        }
        return Status::ok;
    }

    void lock() const {
        if (try_lock())
            return;
        while (contend() != Status::ok)
            yield();
    }

    void unlock() const {
        if (__atomic_exchange_n(&state, 0, __ATOMIC_RELEASE) == 2)
            wake_word(state);
    }
};

inline void notify(u32 &sequence, usize count) {
    __atomic_fetch_add(&sequence, 1, __ATOMIC_RELEASE);
    wake_word(sequence, count);
}
} // namespace detail

class Mutex {
    u32 state_{};

  public:
    Mutex() = default;
    Mutex(const Mutex &) = delete;
    Mutex &operator=(const Mutex &) = delete;

    bool try_lock() { return detail::MutexWord{state_}.try_lock(); }

    void lock() { detail::MutexWord{state_}.lock(); }

    void unlock() { detail::MutexWord{state_}.unlock(); }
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

  public:
    ConditionVariable() = default;
    ConditionVariable(const ConditionVariable &) = delete;
    ConditionVariable &operator=(const ConditionVariable &) = delete;

    void notify_one() { detail::notify(sequence_, 1); }

    void notify_all() { detail::notify(sequence_, ~usize{}); }

    template <class Predicate> void wait(LockGuard &locked, Predicate ready) {
        while (!ready()) {
            locked.park(sequence_, __atomic_load_n(&sequence_, __ATOMIC_ACQUIRE));
        }
    }
};

// Every bit pattern is a valid word on a sufficiently wide machine.
// Keep the status and mask in separate registers for a fallible lookup.
[[nodiscard]] inline Result<u64> affinity_word(u32 index, u64 id) {
    u64 mask{}, word = index;
    const auto rc = detail::invoke_registers(abi::Call::affinity, id, mask, word);
    if (rc < 0)
        return std::unexpected(Status(rc));
    return mask;
}

inline u64 affinity_word(u32 index) {
    if (!index)
        return __atomic_load_n(&current_rings().completions->thread.affinity, __ATOMIC_ACQUIRE);
    // The current thread stays live and words beyond the set read as zero.
    return *affinity_word(index, 0);
}

inline u64 affinity() {
    return affinity_word(0);
}

[[nodiscard]] inline Result<u64> affinity(u64 id) {
    return affinity_word(0, id);
}

inline Status set_affinity_words(const u64 *words, u32 count, u64 id = 0) {
    return as_status(detail::invoke(abi::Call::affinity_set, id, detail::address(words), count));
}

inline Status pin_cpu(u32 target, u64 id = 0) {
    return as_status(detail::invoke(abi::Call::affinity, id, u64{1} << (target % 64), target / 64));
}

inline Status set_affinity(u64 mask, u64 id = 0) {
    if (!mask)
        return Status::invalid;
    return as_status(detail::invoke(abi::Call::affinity, id, mask));
}

[[nodiscard]] inline Result<u64> join_thread(u64 id) {
    u64 value{}, unused{};
    const auto status = detail::invoke_registers(abi::Call::join, id, value, unused);
    if (status < 0)
        return std::unexpected(Status(status));
    return value;
}

[[nodiscard]] inline Status detach_thread(u64 id) {
    return as_status(detail::invoke(abi::Call::thread_detach, id));
}

class Thread {
  public:
    using Entry = i32 (*)(void *);

  private:
    Entry entry_{};
    void *argument_{};
    u64 id_{};

    [[nodiscard]] Status create(Entry entry, void *argument, u64 mask, u32 index) {
        if (!entry || id_)
            return Status::invalid;
        entry_ = entry;
        argument_ = argument;
        auto id =
            detail::create_thread(detail::address(trampoline), detail::address(this), mask, index);
        if (id > 0)
            id_ = id;
        return as_status(id);
    }

    [[noreturn]] static void trampoline(Thread *self, abi::Submissions *sq,
                                        const abi::Completions *cq, u64 storage) {
        detail::run_thread(self->entry_, self->argument_, {sq, cq}, storage);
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
        return create(entry, argument, mask, 0);
    }

    [[nodiscard]] Status start_on(Entry entry, void *argument, u32 target) {
        return create(entry, argument, u64{1} << (target % 64), target / 64);
    }

    [[nodiscard]] Result<i32> join() {
        if (!id_)
            return std::unexpected(Status::invalid);
        auto result = join_thread(id_);
        if (result)
            id_ = 0;
        return result.transform([](u64 value) { return i32(value); });
    }

    u64 id() const { return id_; }
};
} // namespace xc
