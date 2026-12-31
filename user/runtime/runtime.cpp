#include "heap_lock.hpp"
#include <xc/elf/link.hpp>
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <new>
#include <utility>

namespace {
using namespace xc;
using link::Callback;

extern "C" Callback __preinit_array_start[], __preinit_array_end[];
extern "C" Callback __init_array_start[], __init_array_end[];
extern "C" Callback __fini_array_start[], __fini_array_end[];

const abi::Startup *startup;
const link::Context *graph;
link::Module main_module;
link::Layout layout;

struct Cleanup {
    Cleanup *next;
    void (*function)(void *);
    void *argument;
    void *dso;

    void run() {
        function(argument);
        delete this;
    }
};

Cleanup *cleanup;
constinit Mutex cleanup_lock;
constinit thread_local Rings local_rings{};
constinit thread_local Cleanup *destructors{};

struct ThreadControl {
    ThreadControl *self;
    Mapping allocation;
};

const link::Module &module(usize index) {
    return graph ? graph->modules[index] : main_module;
}

void prepare_tls(const abi::Startup &info, const link::Context *context) {
    startup = &info;
    graph = context;
    if (!graph) {
        main_module.tls = info.tls;
        if (!layout.add(info.tls, main_module.offset))
            exit_process(126);
        return;
    }
    for (usize i = 0; i < graph->count; ++i) {
        u64 offset;
        if (!layout.add(module(i).tls, offset) || offset != module(i).offset)
            exit_process(126);
    }
}

[[nodiscard]] bool install(Rings rings) {
    const auto alignment = max(page_size, layout.alignment);
    if (layout.bytes > ~u64{} - alignment || layout.bytes + alignment > ~u64{} - page_size)
        return false;
    const auto offset = align_up(layout.bytes, layout.alignment);
    const auto length = align_up(offset + sizeof(ThreadControl));
    auto memory = Mapping::create({.length = length, .alignment = alignment});
    if (!memory)
        return false;
    const auto tp = memory->address() + offset;
    for (usize i = 0; i < (graph ? graph->count : 1); ++i) {
        const auto &m = module(i);
        if (m.tls.initialized)
            memcpy(reinterpret_cast<void *>(tp - m.offset),
                   reinterpret_cast<const void *>(m.tls.address), m.tls.initialized);
        // Anonymous pages already contain zeros, including the TLS BSS.
    }
    if (set_thread_pointer(tp) != Status::ok)
        return false;
    auto *control = reinterpret_cast<ThreadControl *>(tp);
    ::new (control) ThreadControl{control, std::move(*memory)};
    local_rings = rings;
    return true;
}

void run_local_destructors() {
    while (destructors) {
        auto *action = destructors;
        destructors = action->next;
        action->run();
    }
}

void initialize() {
    for (auto *fn = __preinit_array_start; fn != __preinit_array_end; ++fn)
        (*fn)();
    if (!graph) {
        for (auto *fn = __init_array_start; fn != __init_array_end; ++fn)
            (*fn)();
        return;
    }
    for (usize i = 0; i < graph->count; ++i) {
        const auto &m = module(graph->order[i]);
        if (m.init)
            m.init();
        for (usize j = 0; j < m.init_count; ++j)
            m.initializers[j]();
    }
}

void finalize() {
    if (!graph) {
        for (auto *fn = __fini_array_end; fn != __fini_array_start;)
            (*--fn)();
        return;
    }
    for (usize i = graph->count; i; --i) {
        const auto &m = module(graph->order[i - 1]);
        for (usize j = m.fini_count; j; --j)
            m.finalizers[j - 1]();
        if (m.fini)
            m.fini();
    }
}
} // namespace

Rings xc::current_rings() {
    return local_rings;
}

Result<u32> xc::fork_process() {
    // __cxa_atexit allocates while holding cleanup_lock. Follow the same
    // order so the snapshot contains complete lists. Only this thread
    // owns the locks at the split and both copies release them on return.
    LockGuard callbacks(cleanup_lock);
    LockGuard heap(detail::heap_lock);
    const auto rc = detail::invoke(abi::Call::fork_process);
    return decode_value(rc).transform([](u64 value) { return u32(value); });
}

void xc::detail::teardown_thread() {
    run_local_destructors();
    // The control block lives inside its own allocation. Move the owner to
    // the stack before destroying the block and clearing FS.base.
    auto *control = reinterpret_cast<ThreadControl *>(thread_pointer());
    auto allocation = std::move(control->allocation);
    control->~ThreadControl();
    set_thread_pointer(0);
}

[[noreturn]] void xc::detail::run_thread(i32 (*entry)(void *), void *argument, Rings rings) {
    if (!install(rings))
        exit_process(125);
    exit_thread(entry(argument));
}

const abi::Startup &xc::environment() {
    return *startup;
}

extern "C" {
[[gnu::visibility("hidden")]] void *__dso_handle = &__dso_handle;

void *__tls_get_addr(const u64 *index) {
    const auto id = index[0];
    if (!id || id > (graph ? graph->count : 1))
        __builtin_trap();
    const auto &m = module(id - 1);
    if (index[1] > m.tls.size)
        __builtin_trap();
    return reinterpret_cast<void *>(detail::address(__builtin_thread_pointer()) - m.offset +
                                    index[1]);
}

int __cxa_atexit(void (*fn)(void *), void *arg, void *dso) {
    LockGuard guard(cleanup_lock);
    cleanup = new Cleanup{cleanup, fn, arg, dso};
    return 0;
}

void __cxa_finalize(void *dso) {
    for (;;) {
        Cleanup *action;
        {
            LockGuard guard(cleanup_lock);
            auto **cursor = &cleanup;
            while (*cursor && dso && (*cursor)->dso != dso)
                cursor = &(*cursor)->next;
            if (!*cursor)
                return;
            action = *cursor;
            *cursor = action->next;
        }
        action->run();
    }
}

int __cxa_thread_atexit(void (*fn)(void *), void *argument, void *dso) {
    destructors = new Cleanup{destructors, fn, argument, dso};
    return 0;
}

int __cxa_guard_acquire(u64 *guard) {
    auto *word = reinterpret_cast<u32 *>(guard);
    // The low byte is the ABI's initialized flag. Bit 8 marks the constructor.
    for (;;) {
        u32 expected = 0;
        if (__atomic_compare_exchange_n(word, &expected, 256, false, __ATOMIC_ACQUIRE,
                                        __ATOMIC_ACQUIRE))
            return 1;
        if (expected & 1)
            return 0;
        wait_word(*word, 256);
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

int app_main(const xc::abi::Startup &);

extern "C" [[noreturn]] void _start(const xc::abi::Startup *info, abi::Submissions *sq,
                                    const abi::Completions *cq, const link::Context *context) {
    prepare_tls(*info, context);
    if (!install({sq, cq}))
        exit_process(125);
    initialize();
    const int status = app_main(*info);
    run_local_destructors();
    __cxa_finalize(nullptr);
    finalize();
    detail::teardown_thread();
    exit_process(status);
}
