#include "bench/affinity.hpp"
#include "client/console.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <utility>

namespace {
using namespace services;
using abi::Call;
constexpr u64 watchdog_ms = 10000;
constexpr usize all = ~usize{};

// A cancelled mapping may be gone by the time the owner cleans up.
i64 wake(u64 address, usize count = all) {
    return detail::invoke(Call::wake_word, address, count);
}

class Waiters {
    struct Worker {
        u64 address{};
        Status expected{};
        u32 phase{}, stopping{};
        Thread thread;

        static i32 park(void *arg) {
            auto &self = *static_cast<Worker *>(arg);
            __atomic_store_n(&self.phase, 1, __ATOMIC_RELEASE);
            if (__atomic_load_n(&self.stopping, __ATOMIC_ACQUIRE))
                return i32(Status::cancelled);
            const auto rc = detail::invoke(Call::wait_word, self.address, 0,
                                           Deadline::after(watchdog_ms).absolute_ns());
            __atomic_store_n(&self.phase, 2, __ATOMIC_RELEASE);
            return i32(rc);
        }
    };

    static constexpr unsigned capacity = 12;
    Worker workers_[capacity];
    unsigned used_{};

  public:
    ~Waiters() {
        // Release partial batches before Thread destructors join. Each wait
        // also has a deadline in case a failed test lost a wake.
        for (auto &worker : workers_)
            if (worker.thread.id()) {
                __atomic_store_n(&worker.stopping, 1, __ATOMIC_RELEASE);
                (void)wake(worker.address);
            }
    }

    bool add(u64 address, unsigned count, Status expected = Status::ok) {
        if (count > capacity - used_)
            return false;
        for (unsigned i = 0; i < count; ++i) {
            auto &worker = workers_[used_];
            worker.address = address;
            worker.expected = expected;
            if (worker.thread.start(Worker::park, &worker, 1) != Status::ok)
                return false;
            ++used_;
        }
        return true;
    }

    bool parked() const {
        // All participants are pinned to CPU 0. A timer can preempt a worker
        // between publishing phase 1 and entering the kernel. Run one full
        // FIFO turn without preemption before inspecting those phases.
        const auto start = clock_ms();
        do {
            const auto before = cpu_statistics(0);
            yield();
            const auto after = cpu_statistics(0);
            if (!before || !after)
                return false;
            if (after->timer_irqs != before->timer_irqs)
                continue;
            bool started = true;
            for (unsigned i = 0; i < used_; ++i) {
                const auto phase = __atomic_load_n(&workers_[i].phase, __ATOMIC_ACQUIRE);
                if (phase == 2)
                    return false;
                started &= phase == 1;
            }
            if (started)
                return true;
        } while (clock_ms() - start < watchdog_ms);
        return false;
    }

    bool check() {
        for (unsigned i = 0; i < used_; ++i) {
            auto &worker = workers_[i];
            auto result = worker.thread.join();
            if (!result || *result != i32(worker.expected))
                return false;
        }
        return true;
    }
};

bool empty_wake() {
    auto page = Mapping::allocate(1);
    if (!page)
        return false;
    const auto va = page->address();
    return wake(va) == 0 && wake(va + 1) == i32(Status::invalid) &&
           wake(va, 0) == i32(Status::invalid) && page->protect(Access::none) == Status::ok &&
           wake(va) == i32(Status::fault) && page->unmap() == Status::ok &&
           wake(va) == i32(Status::fault);
}

// Keep even an unmapped address as an integer. No user access is needed
// to distinguish a stale translation from a valid wait key.
Status poll(u64 va, u32 expected, u64 timeout = 0) {
    return Status(
        detail::invoke(Call::wait_word, va, expected, Deadline::after(timeout).absolute_ns()));
}

bool probe(u64 va, u32 value) {
    for (unsigned i = 0; i < 8; ++i)
        if (poll(va, ~value) != Status::conflict || poll(va, value) != Status::timeout)
            return false;
    return true;
}

bool inaccessible(u64 va) {
    return poll(va, 0) == Status::fault && wake(va) == i32(Status::fault);
}

// Synchronize entirely in user mode. A wait on the barrier could replace
// the cached word. Keep the writer alive until the reader has rechecked it
// so thread stack teardown cannot mask a missed invalidation.
bool observe(const u32 &word, u32 target) {
    const auto deadline = clock_ms() + watchdog_ms;
    for (;;) {
        const auto seen = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
        if (seen >= target)
            return seen == target;
        if (clock_ms() >= deadline)
            return false;
        asm volatile("pause" ::: "memory");
    }
}

enum class Race { probe_only, cancellation, expiry };

template <class Change, class Check>
bool remote_change(u64 va, u32 value, Change change, Check check, Race race = Race::probe_only) {
    struct Test {
        Change &change;
        u32 request{}, done{};
    } test{change};

    auto edit = [](void *arg) -> i32 {
        auto &test = *static_cast<Test *>(arg);
        __atomic_store_n(&test.done, 1, __ATOMIC_RELEASE);
        if (!observe(test.request, 1))
            return 1;
        const bool ok = cpu() == 1 && test.change();
        __atomic_store_n(&test.done, ok ? 2 : 3, __ATOMIC_RELEASE);
        return observe(test.request, 2) && ok ? 0 : 1;
    };
    Thread peer;
    if (peer.start(edit, &test, 2) != Status::ok)
        return false;
    ScopeExit unblock{[&] { __atomic_store_n(&test.request, 2, __ATOMIC_RELEASE); }};
    if (!observe(test.done, 1) || cpu() != 0 || !probe(va, value))
        return false;
    __atomic_store_n(&test.request, 1, __ATOMIC_RELEASE);
    if (race != Race::probe_only) {
        // Revocation can win before insertion or cancel a registered wait.
        const auto status = poll(va, value, race == Race::expiry ? 1 : watchdog_ms);
        if (status != Status::fault && status != Status::cancelled &&
            !(race == Race::expiry && status == Status::timeout))
            return false;
    }
    if (!observe(test.done, 2) || !check())
        return false;
    __atomic_store_n(&test.request, 2, __ATOMIC_RELEASE);
    unblock.release();
    const auto result = peer.join();
    return result && !*result;
}

bool translations() {
    constexpr usize pages = 65, offset = pages * page_size - sizeof(u32);
    auto range = Mapping::allocate(pages);
    if (!range)
        return false;
    const auto va = range->address() + offset;
    auto *word = reinterpret_cast<volatile u32 *>(va);
    *word = 11;
    auto first = range->snapshot();
    // Two offsets hit the same cached page but refer to different words.
    if (!first || poll(va, 11, 1) != Status::timeout || !probe(va, 11) ||
        !probe(va - sizeof(u32), 0) || !probe(va, 11))
        return false;
    *word = 22;
    if (!probe(va, 22) || !probe(first->address() + offset, 11) || !probe(va, 22) ||
        range->protect(Access::none) != Status::ok || !inaccessible(va) ||
        range->protect(Access::read_write) != Status::ok)
        return false;
    auto second = range->snapshot();
    const auto write = [&] {
        *word = 33;
        return true;
    };
    const auto isolated = [&] { return probe(va, 33) && probe(second->address() + offset, 22); };
    if (!second || !remote_change(va, 22, write, isolated))
        return false;
    const auto revoked = [&] { return inaccessible(va); };
    const auto deny = [&] { return range->protect(Access::none) == Status::ok; };
    const auto remove = [&] { return range->unmap() == Status::ok; };
    // A long unmap drains the root instead of retiring individual leaves.
    return remote_change(va, 33, deny, revoked, Race::cancellation) &&
           range->protect(Access::read_write) == Status::ok &&
           remote_change(va, 33, remove, revoked, Race::cancellation);
}

bool remapping() {
    auto object = create_memory(2);
    if (!object)
        return false;
    auto anchors = Mapping::map(object->get(), true);
    auto view = Mapping::create({.length = page_size, .memory = object->get()});
    if (!anchors || !view)
        return false;
    constexpr usize offset = 3 * sizeof(u32);
    const auto base = view->address(), va = base + offset;
    auto *values = anchors->data<volatile u32>();
    values[3] = 41;
    values[page_size / sizeof(u32) + 3] = 42;
    auto replace = [&](Handle handle) {
        if (view->unmap() != Status::ok)
            return false;
        auto next = Mapping::create({.length = page_size,
                                     .address = base,
                                     .offset = handle ? page_size : 0,
                                     .memory = handle});
        if (!next || next->address() != base)
            return false;
        *view = std::move(*next);
        return true;
    };
    // Keep both backing frames alive so reuse cannot disguise an old PA.
    auto shared = [&] { return replace(object->get()); };
    if (!remote_change(va, 41, shared, [&] { return probe(va, 42); }))
        return false;
    // All three views now read zero. Only a shared view can wake the alias.
    values[page_size / sizeof(u32) + 3] = 0;
    Waiters group;
    return group.add(anchors->address() + page_size + offset, 1) && group.parked() &&
           probe(va, 0) && replace({}) && wake(va) == 0 && probe(va, 0) && wake(va) == 0 &&
           shared() && wake(va) == 1 && group.check();
}

bool expiry() {
    EventLoop loop;
    Event event{};
    if (loop.wait(event, 1) != Status::timeout || loop.wait(event, 1) != Status::timeout)
        return false;
    u32 word{};
    Thread first;
    auto expire = [](void *p) { return i32(wait_word(*static_cast<u32 *>(p), 0, 1)); };
    if (first.start(expire, &word, 1) != Status::ok)
        return false;
    const auto stale = first.id();
    auto result = first.join();
    if (!result || *result != i32(Status::timeout) || wake_word(word) != 0)
        return false;
    Waiters next;
    return next.add(detail::address(&word), 1) && next.parked() &&
           set_affinity(1, stale) == Status::invalid &&
           detail::invoke(Call::join, stale) == i32(Status::invalid) && wake_word(word) == 1 &&
           next.check();
}

bool rearm() {
    // CPU 0 wakes a timed wait armed on CPU 1. The next wait on this
    // same slot must survive the old deadline, both locally and after
    // migrating to a different timer tree.
    struct Case {
        u32 target;
        u32 first{}, next{}, entered{};
    };

    auto test = [](void *arg) -> i32 {
        auto &state = *static_cast<Case *>(arg);
        __atomic_store_n(&state.entered, 1, __ATOMIC_RELEASE);
        if (wait_word(state.first, 0, 60) != Status::ok || pin_cpu(state.target) != Status::ok ||
            !benchmark::pinned(state.target))
            return 1;
        const auto start = clock_ms();
        return wait_word(state.next, 0, 120) == Status::timeout && clock_ms() - start >= 120 ? 0
                                                                                             : 1;
    };
    for (auto target : {0u, 1u}) {
        Case state{target};
        Thread worker;
        if (worker.start(test, &state, 2) != Status::ok)
            return false;
        const auto until = clock_ms() + watchdog_ms;
        for (;;) {
            if (__atomic_load_n(&state.entered, __ATOMIC_ACQUIRE)) {
                const auto count = wake_word(state.first);
                if (count == 1)
                    break;
                if (count < 0)
                    return false;
            }
            if (clock_ms() >= until)
                return false;
            yield();
        }
        auto result = worker.join();
        if (!result || *result || wake_word(state.first) != 0 || wake_word(state.next) != 0)
            return false;
    }
    return true;
}

bool keys() {
    auto page = Mapping::allocate(1);
    auto object = create_memory(1);
    if (!page || !object)
        return false;
    *page->data<volatile u32>() = 0; // Force both private views to start on the same frame.
    auto copy = page->snapshot();
    auto first = Mapping::map(object->get(), true);
    auto second = Mapping::map(object->get(), true);
    if (!copy || !first || !second)
        return false;
    const auto a = page->address(), b = copy->address();
    const auto x = first->address(), y = second->address();
    Waiters group;
    if (!group.add(a, 3) || !group.add(b, 2) || !group.add(x, 3) || !group.add(y, 3) ||
        !group.add(x + sizeof(u32), 1) || !group.parked())
        return false;
    if (wake(a, 0) != i32(Status::invalid) || wake(b) != 2)
        return false;
    page->data<volatile u32>()[1] = 1; // Keep waits on a through a COW fault.
    return wake(a, 1) == 1 && wake(a) == 2 && wake(a) == 0 && wake(y, 2) == 2 && wake(x) == 4 &&
           wake(y) == 0 && wake(y + sizeof(u32)) == 1 && group.check();
}

bool cancel() {
    auto object = create_memory(1);
    if (!object)
        return false;
    auto first = Mapping::map(object->get(), true);
    auto second = Mapping::map(object->get(), true);
    auto third = Mapping::map(object->get(), true);
    if (!first || !second || !third)
        return false;
    const auto a = first->address(), b = second->address(), c = third->address();
    Waiters group;
    return group.add(a, 3, Status::cancelled) && group.add(b, 3, Status::cancelled) &&
           group.add(c, 2) && group.parked() && first->unmap() == Status::ok &&
           second->protect(Access::none) == Status::ok && wake(a) == i32(Status::fault) &&
           wake(b) == i32(Status::fault) && wake(c) == 2 && group.check() &&
           second->protect(Access::read_write) == Status::ok && wake(b) == 0;
}

bool mapped_ranges() {
    auto object = create_memory(3);
    if (!object)
        return false;
    auto full = Mapping::map(object->get(), true);
    auto middle =
        Mapping::create({.length = page_size, .offset = page_size, .memory = object->get()});
    if (!full || !middle)
        return false;
    object->reset();
    const auto base = full->address(), mid = base + page_size, alias = middle->address();
    Waiters group;
    if (!group.add(base, 1) || !group.add(mid, 2, Status::cancelled) || !group.add(alias, 2) ||
        !group.add(mid, 1, Status::cancelled) || !group.add(mid + page_size, 1) || !group.parked())
        return false;

    // The child unmaps the same VA. Its inherited view must not give it
    // ownership of any of the parent's waiters.
    const auto pid = fork_process();
    if (!pid)
        return false;
    if (!*pid)
        exit_process(full->unmap() == Status::ok ? 0 : 1);
    const auto child = wait_process(*pid);
    return child && child->vector == -1 && !child->code &&
           protect_range(mid, page_size, Access::none) == Status::ok && inaccessible(mid) &&
           protect_range(mid, page_size, Access::read_write) == Status::ok && wake(mid) == 2 &&
           !wake(alias) && wake(base) == 1 && wake(mid + page_size) == 1 && group.check();
}

bool last_mapping() {
    auto object = create_memory(1);
    if (!object)
        return false;
    auto view = Mapping::map(object->get(), true);
    if (!view)
        return false;
    object->reset();
    const auto va = view->address();
    *view->data<volatile u32>() = 43;
    return remote_change(
        va, 43, [&] { return view->unmap() == Status::ok; }, [&] { return inaccessible(va); },
        Race::expiry);
}

bool processes() {
    auto page = Mapping::allocate(1);
    auto object = create_memory(1);
    if (!page || !object)
        return false;
    auto shared = Mapping::map(object->get(), true);
    if (!shared)
        return false;
    const auto a = page->address(), b = shared->address();
    Waiters parent;
    if (!parent.add(a, 1) || !parent.add(b, 1) || !parent.parked())
        return false;
    auto first = fork_process();
    if (!first)
        return false;
    if (!*first)
        exit_process(wake(a) == 0 && wake(b) == 1 ? 0 : 1);
    auto child = wait_process(*first);
    if (!child || child->vector != -1 || child->code || wake(a) != 1 || wake(b) != 0 ||
        !parent.check())
        return false;

    auto second = fork_process();
    if (!second)
        return false;
    if (!*second) {
        Waiters pending;
        // Prove a wait was enqueued, then stop with the other five pending.
        exit_process(pending.add(b, 6) && pending.parked() && wake(b, 1) == 1 ? 37 : 1);
    }
    const bool stale = wait_process(*first) == std::unexpected(Status::missing);
    child = wait_process(*second);
    if (!stale || !child || child->vector != -1 || child->code != 37 || wake(b) != 0 ||
        wait_process(*second) != std::unexpected(Status::missing))
        return false;
    Waiters reused;
    return reused.add(b, 6) && reused.parked() && wake(b) == 6 && reused.check();
}
} // namespace

int app_main(const abi::Startup &) {
    const benchmark::Affinity mask;
    if (!mask || set_affinity(1) != Status::ok) {
        line("WAITTEST FAIL stage=affinity");
        return 1;
    }
    ScopeExit restore{[&] { (void)mask.apply(); }};
    if (cpu() != 0) {
        line("WAITTEST FAIL stage=migration");
        return 1;
    }

    struct Test {
        const char *name;
        bool (*run)();
    };

    constexpr Test tests[] = {{"empty", empty_wake},
                              {"expiry", expiry},
                              {"rearm", rearm},
                              {"keys", keys},
                              {"cancel", cancel},
                              {"ranges", mapped_ranges},
                              {"last_mapping", last_mapping},
                              {"processes", processes},
                              {"translations", translations},
                              {"remap", remapping}};
    for (auto test : tests)
        if (!test.run()) {
            Text<64> failure;
            line(failure.append("WAITTEST FAIL stage=").append(test.name).c_str());
            return 1;
        }
    line("WAITTEST PASS");
    return 0;
}
