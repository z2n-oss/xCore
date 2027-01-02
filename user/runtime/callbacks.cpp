#include "crt.hpp"
#include <xc/heap.hpp>
#include <xc/memory.hpp>
#include <memory>
#include <type_traits>

namespace {
using namespace xc;

struct Action {
    void (*function)(void *);
    void *argument;

    explicit operator bool() const { return function; }

    void operator()() const { function(argument); }
};

enum class Order { next, last };

class Callbacks {
    struct Entry {
        Entry *next;
        Action action;
        void *dso;
    };

    Entry *head_{};

  public:
    [[nodiscard]] int add(Action action, void *dso, Order order = Order::next) {
        if (!action)
            return -1;
        auto *storage = allocate_bytes(sizeof(Entry), alignof(Entry));
        if (!storage)
            return -1;
        auto **slot = &head_;
        if (order == Order::last)
            while (*slot)
                slot = &(*slot)->next;
        *slot = std::construct_at(static_cast<Entry *>(storage), *slot, action, dso);
        return 0;
    }

    [[nodiscard]] Action take(void *dso = nullptr) {
        auto **cursor = &head_;
        while (*cursor && dso && (*cursor)->dso != dso)
            cursor = &(*cursor)->next;
        if (!*cursor)
            return {};
        // The callback can exit its thread without unwinding its caller.
        // Release the node before handing the action to application code.
        UniqueResource<Entry *, free_bytes> entry{*cursor};
        static_assert(std::is_trivially_destructible_v<Entry>);
        *cursor = entry->next;
        return entry->action;
    }
};

constinit Mutex cleanup_lock;
constinit Callbacks process{};
constinit bool closed{};
constinit thread_local Callbacks local{};

enum class Drain { manual, terminal };

Action take_process_callback(Drain mode, void *dso = nullptr) {
    LockGuard guard(cleanup_lock);
    auto action = process.take(dso);
    if (!action && mode == Drain::terminal)
        closed = true;
    return action;
}
} // namespace

LockGuard xc::crt::lock_callbacks() {
    return LockGuard{cleanup_lock};
}

// Thread-specific destructors can release locks in notify_all_at_thread_exit.
// Language TLS destructors registered before and after this must run first.
bool xc::crt::after_thread_locals(void (*callback)(void *), void *argument) {
    return local.add({callback, argument}, nullptr, Order::last) == 0;
}

void xc::crt::drain_thread_callbacks() {
    while (auto action = local.take())
        action();
}

void xc::crt::finish_process_callbacks() {
    while (auto action = take_process_callback(Drain::terminal))
        action();
}

extern "C" {
[[gnu::visibility("hidden")]] void *__dso_handle = &__dso_handle;

int __cxa_atexit(void (*fn)(void *), void *argument, void *dso) {
    LockGuard guard(cleanup_lock);
    return closed ? -1 : process.add({fn, argument}, dso);
}

void __cxa_finalize(void *dso) {
    while (auto action = take_process_callback(Drain::manual, dso))
        action();
}

int __cxa_thread_atexit(void (*fn)(void *), void *argument, void *dso) {
    return local.add({fn, argument}, dso);
}

int __cxa_guard_acquire(u64 *guard) {
    auto *word = reinterpret_cast<u32 *>(guard);
    // The low byte is the ABI's initialized flag. Reserve bit 8 for the constructor.
    constexpr u32 constructing = 1u << 8;
    for (;;) {
        u32 expected = 0;
        if (__atomic_compare_exchange_n(word, &expected, constructing, false, __ATOMIC_ACQUIRE,
                                        __ATOMIC_ACQUIRE))
            return 1;
        if (expected & 1)
            return 0;
        wait_word(*word, constructing);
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
