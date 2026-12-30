#include "protocol.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;

volatile u64 global = 123;
alignas(64) constinit thread_local volatile u64 local = 19;

bool incomplete() {
    EventLoop loop;
    if (loop.post(service(echo), 44, message(Op::ping)) != Status::ok ||
        fork_process().status != Status::busy)
        return false;
    Event event;
    return loop.wait(event, 2000) == Status::ok && event.status == Status::ok && event.cookie == 44;
}

bool isolated() {
    auto object = create_memory(1);
    if (!object)
        return false;
    auto shared = Mapping::map(object.value.get(), true);
    auto memory = Mapping::allocate(3);
    if (!shared || !memory)
        return false;
    auto *s = shared.value.data<volatile u64>();
    auto *p = memory.value.data<volatile u8>();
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
    if (!forked.value) {
        if (environment().pid == pid || tid == thread_id() || thread_pointer() != tp ||
            local != 71 || stack != 202 || global != 456 || p[0] != 10 ||
            current_rings().submissions->tail || current_rings().completions->tail)
            exit_process(10);
        stack = 303;
        global = 457;
        local = 72;
        p[0] = 11;
        p[2 * page_size] = 89;
        if (detail::invoke(abi::Call::stats, memory.value.address() + page_size))
            exit_process(11);
        auto alias = Mapping::map(object.value.get(), true);
        if (!alias)
            exit_process(12);
        *alias.value.data<volatile u64>() = environment().pid;
        if (*s != environment().pid ||
            request(service(echo), message(Op::ping)).status != Status::ok)
            exit_process(13);
        exit_process(42);
    }
    const auto child = wait_process(forked.value);
    const auto after = statistics();
    return child && child.value.code == 42 && child.value.vector == -1 &&
           wait_process(forked.value).status == Status::missing && *s == forked.value &&
           p[0] == 10 && p[page_size] == 77 && !p[2 * page_size] && environment().pid == pid &&
           global == 456 && local == 71 && stack == 202 && before.cow_copies < after.cow_copies &&
           before.forks + 1 == after.forks && before.processes == after.processes &&
           before.threads == after.threads && before.handles == after.handles &&
           request(service(echo), message(Op::ping)).status == Status::ok;
}

bool late_wait() {
    auto forked = fork_process();
    if (!forked)
        return false;
    if (!forked.value) {
        asm volatile("movq (%0), %%rax" ::"r"(u64{0}) : "rax", "memory");
        exit_process(1);
    }
    sleep_ms(20);
    auto child = wait_process(forked.value);
    return child && child.value.vector == 14 && child.value.code == -1;
}

struct Sync {
    u32 waiting;
    u32 word;
};

i32 await(void *ptr) {
    auto &sync = *static_cast<Sync *>(ptr);
    __atomic_store_n(&sync.waiting, 1, __ATOMIC_RELEASE);
    auto rc = wait_word(sync.word, 0, 2000);
    return rc == Status::ok || rc == Status::conflict ? 0 : 1;
}

bool multithreaded() {
    Sync sync{};
    Thread thread;
    if (thread.start(await, &sync, 2) != Status::ok)
        return false;
    while (!__atomic_load_n(&sync.waiting, __ATOMIC_ACQUIRE))
        yield();
    sleep_ms(10);
    auto forked = fork_process();
    if (!forked)
        return false;
    if (!forked.value) {
        // The parent's other thread is not a member of this process.
        if (thread.join().status != Status::invalid)
            exit_process(1);
        __atomic_store_n(&sync.word, 1, __ATOMIC_RELEASE);
        if (wake_word(sync.word) != 0)
            exit_process(2);
        exit_process(0);
    }
    __atomic_store_n(&sync.word, 2, __ATOMIC_RELEASE);
    wake_word(sync.word);
    auto worker = thread.join();
    auto child = wait_process(forked.value);
    return child && !child.value.code && worker && !worker.value &&
           __atomic_load_n(&sync.word, __ATOMIC_ACQUIRE) == 2;
}
} // namespace

int app_main(const abi::Startup &) {
    if (!incomplete() || wait_process(environment().pid).status != Status::missing)
        return 1;
    line("PASS fork queue admission");
    if (!isolated())
        return 2;
    line("PASS fork private, shared, TLS and IPC");
    if (!late_wait())
        return 3;
    line("PASS fork late wait and fault");
    if (!multithreaded())
        return 4;
    line("PASS fork calling thread and private wait");
    for (unsigned i = 0; i < 32; ++i)
        if (!isolated())
            return 5;
    line("FORK PASS");
    return 0;
}
