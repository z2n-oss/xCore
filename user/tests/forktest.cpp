#include "bench/affinity.hpp"
#include "client/console.hpp"
#include "protocol/echo.hpp"
#include "forkstress.hpp"
#include <xc/objects.hpp>
#include <xc/heap.hpp>
#include <xc/thread.hpp>
#include <new>
#include <utility>

namespace {
using namespace services;

volatile u64 global = 123;
alignas(64) constinit thread_local volatile u64 local = 19;

bool incomplete() {
    EventLoop loop;
    if (!loop.post(service(Slot::echo), 44, message(EchoOp::ping)) ||
        fork_process() != std::unexpected(Status::busy))
        return false;
    Event event;
    return loop.wait(event, 2000) == Status::ok && event.status == Status::ok && event.cookie == 44;
}

// A listener can fork while a grant waits for delivery. Only after the
// fork does the parent tell the second child which handle to inspect.
bool mailbox_grant() {
    struct Signal {
        forkstress::Gate queued, delivered;
        Handle grant;
    };

    auto channel = create_channel();
    auto memory = create_memory(1);
    if (!channel || !memory)
        return false;
    auto mapping = Mapping::map(memory->get(), true);
    if (!mapping)
        return false;
    auto &signal = *::new (mapping->data()) Signal{};
    const auto before = statistics();
    forkstress::Children children;
    ScopeExit abort{[&] {
        signal.delivered.cancel();
        channel->reset();
    }};
    auto sender = fork_process();
    if (!sender)
        return false;
    if (!*sender) {
        auto source = create_memory(1);
        EventLoop loop;
        if (!source || !loop.post(channel->get(), 1, {}, source->get()) ||
            loop.flush() != Status::ok)
            exit_process(0);
        source->reset();
        Event result{};
        exit_process(signal.queued.arrive() &&
                             loop.wait(result, forkstress::timeout_ms) == Status::ok &&
                             result.kind == Kind::response && result.status == Status::ok
                         ? 1
                         : 0);
    }
    children.pids[children.count++] = *sender;
    if (!signal.queued.wait())
        return false;
    auto observer = fork_process();
    if (!observer)
        return false;
    if (!*observer)
        exit_process(signal.delivered.wait() &&
                             inspect(signal.grant) == std::unexpected(Status::denied) &&
                             Mapping::map(signal.grant) == std::unexpected(Status::denied)
                         ? 2
                         : 0);
    children.pids[children.count++] = *observer;
    EventLoop loop;
    Event request{};
    if (loop.wait(request, forkstress::timeout_ms) != Status::ok || request.kind != Kind::request ||
        request.source != *sender || !request.memory)
        return false;
    UniqueHandle grant{request.memory};
    signal.grant = grant.get();
    if (!inspect(grant.get()) || !signal.delivered.arrive() ||
        reply(request.token()) != Status::ok || !children.collect())
        return false;
    abort.release();
    grant.reset();
    const auto after = statistics();
    return before.handles == after.handles && before.memory_objects == after.memory_objects;
}

bool isolated() {
    auto object = create_memory(1);
    if (!object)
        return false;
    auto shared = Mapping::map(object->get(), true);
    auto memory = Mapping::allocate(3);
    if (!shared || !memory)
        return false;
    auto *s = shared->data<volatile u64>();
    auto *p = memory->data<volatile u8>();
    p[0] = 10;
    p[page_size] = 77;
    global = 456;
    local = 71;
    volatile u64 stack = 202;
    const auto pid = environment().pid;
    const auto tid = thread_id();
    const auto tp = thread_pointer();
    const auto before = statistics();
    auto forked = fork_process();
    if (!forked)
        return false;
    if (!*forked) {
        if (environment().pid == pid || tid == thread_id() || thread_pointer() != tp ||
            local != 71 || stack != 202 || global != 456 || p[0] != 10 ||
            current_rings().submissions->tail || current_rings().completions->tail)
            exit_process(10);
        stack = 303;
        global = 457;
        local = 72;
        p[0] = 11;
        p[2 * page_size] = 89;
        if (detail::invoke(abi::Call::stats, memory->address() + page_size))
            exit_process(11);
        auto alias = Mapping::map(object->get(), true);
        if (!alias)
            exit_process(12);
        *alias->data<volatile u64>() = environment().pid;
        if (*s != environment().pid ||
            request(service(Slot::echo), message(EchoOp::ping)).status != Status::ok)
            exit_process(13);
        exit_process(42);
    }
    const auto child = wait_process(*forked);
    const auto after = statistics();
    return child && child->code == 42 && child->vector == -1 &&
           wait_process(*forked) == std::unexpected(Status::missing) && *s == *forked &&
           p[0] == 10 && p[page_size] == 77 && !p[2 * page_size] && environment().pid == pid &&
           global == 456 && local == 71 && stack == 202 && before.cow_copies < after.cow_copies &&
           before.forks + 1 == after.forks && before.processes == after.processes &&
           before.threads == after.threads && before.handles == after.handles &&
           request(service(Slot::echo), message(EchoOp::ping)).status == Status::ok;
}

bool late_wait() {
    auto forked = fork_process();
    if (!forked)
        return false;
    if (!*forked) {
        asm volatile("movq (%0), %%rax" ::"r"(u64{0}) : "rax", "memory");
        exit_process(1);
    }
    sleep_ms(20);
    auto child = wait_process(*forked);
    return child && child->vector == 14 && child->code == -1;
}

extern "C" int __cxa_atexit(void (*fn)(void *), void *arg, void *dso);
extern "C" void __cxa_finalize(void *dso);

struct Sync {
    u32 waiting;
    u32 word;
};

void await(void *ptr) {
    auto &sync = *static_cast<Sync *>(ptr);
    __atomic_store_n(&sync.waiting, 1, __ATOMIC_RELEASE);
    auto rc = wait_word(sync.word, 0, 2000);
    exit_thread(rc == Status::ok || rc == Status::conflict ? 0 : 1);
}

bool multithreaded() {
    Sync sync{};
    Thread thread;
    auto finalize = [](void *ptr) {
        if (!__cxa_atexit(await, ptr, ptr))
            __cxa_finalize(ptr);
        return 1;
    };
    if (thread.start(finalize, &sync, 2) != Status::ok)
        return false;
    if (!forkstress::eventually([&] { return __atomic_load_n(&sync.waiting, __ATOMIC_ACQUIRE); }))
        return false;
    sleep_ms(10);
    auto forked = fork_process();
    if (!forked)
        return false;
    if (!*forked) {
        // The parent's other thread is not a member of this process.
        if (thread.join() != std::unexpected(Status::invalid))
            exit_process(1);
        // The worker owns the detached action only in the parent.
        __cxa_finalize(&sync);
        __atomic_store_n(&sync.word, 1, __ATOMIC_RELEASE);
        if (wake_word(sync.word) != 0)
            exit_process(2);
        exit_process(0);
    }
    __atomic_store_n(&sync.word, 2, __ATOMIC_RELEASE);
    wake_word(sync.word);
    auto worker = thread.join();
    auto child = wait_process(*forked);
    return child && !child->code && worker && !*worker &&
           __atomic_load_n(&sync.word, __ATOMIC_ACQUIRE) == 2;
}

bool callback_exit() {
    auto finalize = [](void *tag) {
        if (!__cxa_atexit([](void *) { exit_thread(42); }, nullptr, tag))
            __cxa_finalize(tag);
        return 1;
    };
    // The preceding fork has warmed thread creation and callback storage.
    // One lost small slot per exit would fill an entire 63-slot page.
    const auto before = statistics().free_pages;
    for (unsigned i = 0; i < 64; ++i) {
        Thread worker;
        if (worker.start(finalize, &worker, 2) != Status::ok || worker.join() != 42)
            return false;
    }
    return before == statistics().free_pages;
}

template <u32 digit> void record(void *argument) {
    auto &trace = *static_cast<u32 *>(argument);
    trace = trace * 10 + digit;
}

bool callback_order() {
    u32 trace{}, other{};
    auto nested = [](void *argument) {
        record<1>(argument);
        if (__cxa_atexit(record<2>, argument, argument))
            return;
        __cxa_finalize(argument);
        record<4>(argument);
    };
    const bool registered = !__cxa_atexit(record<3>, &trace, &trace) &&
                            !__cxa_atexit(record<5>, &trace, &other) &&
                            !__cxa_atexit(nested, &trace, &trace);
    __cxa_finalize(&trace);
    __cxa_finalize(&trace);
    const auto first = trace;
    __cxa_finalize(&other);
    return registered && first == 1234 && trace == 12345;
}

// Registering a callback allocates a node under the runtime's cleanup lock.
// Use a private DSO tag so each cycle frees exactly its own allocation.
bool callback_cycle(u32 &count) {
    const auto before = __atomic_load_n(&count, __ATOMIC_RELAXED);
    auto increment = [](void *p) {
        __atomic_fetch_add(static_cast<u32 *>(p), 1, __ATOMIC_RELEASE);
    };
    if (__cxa_atexit(increment, &count, &count))
        return false;
    __cxa_finalize(&count);
    return __atomic_load_n(&count, __ATOMIC_RELAXED) == before + 1;
}

u32 progress, tls_result;

// Touch multiple partial lists outside the callback lock. The forked
// caller must be able to allocate from every class without its siblings.
bool heap_cycle() {
    UniqueResource<u8 *, free_bytes> blocks[6];
    for (u32 i = 0; i < 6; ++i) {
        const auto bytes = 45u << i;
        blocks[i].reset(static_cast<u8 *>(allocate_bytes(bytes)));
        if (!blocks[i])
            return false;
        blocks[i].get()[bytes - 1] = u8(i);
    }
    return true;
}

i32 register_callbacks(void *argument) {
    auto &stop = *static_cast<bool *>(argument);
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE))
        if (!callback_cycle(progress) || !heap_cycle())
            return 1;
    return 0;
}

struct LocalMarker {
    u32 value;

    ~LocalMarker() { tls_result = value; }
};

struct ChildCleanup {
    Mapping report;
    forkstress::Gate finished;
    Thread watchdog;

    ~ChildCleanup() {
        if (report) {
            *report.data<volatile u32>() = tls_result;
            (void)finished.arrive();
        }
    }
};

int runtime_fork() {
    // The child must return through the CRT. Its inherited TLS destructor
    // runs first and its process cleanup publishes the result to the parent.
    static ChildCleanup cleanup;
    thread_local LocalMarker marker{};
    auto memory = create_memory(1);
    if (!memory)
        return 6;
    auto report = Mapping::map(memory->get(), true);
    if (!report)
        return 6;
    const benchmark::Affinity saved_mask;
    if (!saved_mask || set_affinity(1) != Status::ok)
        return 6;
    ScopeExit restore{[&] { (void)saved_mask.apply(); }};
    bool stop{};
    Thread sibling;
    if (sibling.start(register_callbacks, &stop, 2) != Status::ok)
        return 6;
    ScopeExit finish{[&] { __atomic_store_n(&stop, true, __ATOMIC_RELEASE); }};
    for (u32 pass = 1; pass <= 16; ++pass) {
        const auto before = __atomic_load_n(&progress, __ATOMIC_ACQUIRE);
        if (!forkstress::eventually(
                [&] { return __atomic_load_n(&progress, __ATOMIC_ACQUIRE) != before; }))
            return 6;
        marker.value = pass;
        auto pid = fork_process();
        if (!pid)
            return 6;
        if (!*pid) {
            cleanup.report = std::move(*report);
            auto expire = [](void *) -> i32 {
                if (!cleanup.finished.wait())
                    exit_process(125);
                return 0;
            };
            if (cleanup.watchdog.start(expire) != Status::ok)
                return 6;
            u32 count{};
            return heap_cycle() && callback_cycle(count) && callback_order() ? 0 : 6;
        }
        auto child = wait_process(*pid);
        if (!child || child->vector != -1 || child->code || *report->data<volatile u32>() != pass ||
            tls_result)
            return 6;
    }
    finish.release();
    __atomic_store_n(&stop, true, __ATOMIC_RELEASE);
    auto worker = sibling.join();
    if (!worker || *worker)
        return 6;
    line("PASS fork runtime locks and TLS cleanup");
    line("FORK PASS");
    return 0;
}
} // namespace

int app_main(const abi::Startup &startup) {
    if (equal(startup.arguments(), "limits"))
        return forkstress::limits();
    if (equal(startup.arguments(), "stress"))
        return forkstress::run();
    if (!incomplete() || wait_process(environment().pid) != std::unexpected(Status::missing))
        return 1;
    line("PASS fork queue admission");
    if (!mailbox_grant())
        return 7;
    line("PASS fork excludes mailbox grants");
    if (!isolated())
        return 2;
    line("PASS fork private, shared, TLS and IPC");
    if (!late_wait())
        return 3;
    line("PASS fork late wait and fault");
    if (!multithreaded())
        return 4;
    line("PASS fork calling thread and private wait");
    if (!callback_exit())
        return 8;
    line("PASS exit inside callback");
    return runtime_fork();
}
