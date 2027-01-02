#include "crt.hpp"
#include <xc/async/binding.hpp>
#include <xc/elf/link.hpp>

namespace {
using namespace xc;
using link::Callback;

extern "C" Callback __preinit_array_start[], __preinit_array_end[];
extern "C" Callback __init_array_start[], __init_array_end[];
extern "C" Callback __fini_array_start[], __fini_array_end[];

constinit const abi::Initial *startup{};
constinit u16 creation_mask{};
constinit const char *directory{"/"};
constinit const link::Context *modules{};

void initialize(const link::Context *graph) {
    for (auto *fn = __preinit_array_start; fn != __preinit_array_end; ++fn)
        (*fn)();
    if (!graph) {
        for (auto *fn = __init_array_start; fn != __init_array_end; ++fn)
            (*fn)();
        return;
    }
    for (usize i = 0; i < graph->count; ++i) {
        const auto &m = graph->modules[graph->order[i]];
        if (m.init)
            m.init();
        for (usize j = 0; j < m.init_count; ++j)
            m.initializers[j]();
    }
}

void finalize(const link::Context *graph) {
    if (!graph) {
        for (auto *fn = __fini_array_end; fn != __fini_array_start;)
            (*--fn)();
        return;
    }
    for (usize i = graph->count; i; --i) {
        const auto &m = graph->modules[graph->order[i - 1]];
        for (usize j = m.fini_count; j; --j)
            m.finalizers[j - 1]();
        if (m.fini)
            m.fini();
    }
}
} // namespace

const char *xc::working_directory() {
    return directory;
}

xc::u16 xc::file_creation_mask() {
    return __atomic_load_n(&creation_mask, __ATOMIC_RELAXED);
}

xc::u16 xc::set_file_creation_mask(u16 mask) {
    return __atomic_exchange_n(&creation_mask, mask & 0777, __ATOMIC_RELAXED);
}

const abi::Initial &xc::environment() {
    return *startup;
}

Result<u64> xc::fork_process() {
    // A fresh ring pair cannot inherit pending tickets or continuations.
    if (async::detail::active)
        return std::unexpected(Status::busy);
    // Registration allocates while holding the callback lock. Acquire in
    // the same order. Both copies drop their guards on return.
    auto callbacks = crt::lock_callbacks();
    return crt::fork_resources();
}

// A linked resource owner can prepare its snapshot and publish it in
// both copies. Ordinary native programs have no descriptor table.
[[gnu::weak]] Result<u64> xc::crt::fork_resources() {
    return snapshot_process();
}

Result<u64> xc::crt::snapshot_process() {
    HeapSnapshot heap;
    const auto rc = detail::invoke(abi::Call::fork_process);
    return decode_value(rc);
}

void xc::detail::teardown_thread() {
    crt::drain_thread_callbacks();
    crt::release_tls();
}

[[noreturn]] void xc::detail::run_thread(i32 (*entry)(void *), void *argument, Rings rings,
                                         u64 storage) {
    if (crt::install_tls(rings, storage) != Status::ok)
        exit_process(125);
    exit_thread(entry(argument));
}

int app_main(const xc::abi::Startup &);

extern "C" [[noreturn]] void _start(const xc::abi::EntryPage *info, abi::Submissions *sq,
                                    const abi::Completions *cq, const link::Context *context) {
    if (!info->program.valid(info->system.context_bytes))
        exit_process(126);
    crt::enter(info->system, info->program, {sq, cq}, context);
}

[[noreturn]] void xc::crt::enter(const abi::Initial &system, const abi::Startup &program,
                                 Rings rings, const link::Context *context) {
    startup = &system;
    directory = program.directory();
    creation_mask = program.creation_mask & 0777;
    const auto status = prepare_modules(program, context);
    if (status == Status::bad_image)
        exit_process(126);
    if (status != Status::ok || install_tls(rings) != Status::ok)
        exit_process(125);
    modules = context;
    initialize(context);
    finish(app_main(program));
}

[[noreturn]] void xc::crt::finish(int code) {
    crt::drain_thread_callbacks();
    crt::finish_process_callbacks();
    finalize(modules);
    // A process finalizer can register additional thread-local callbacks.
    detail::teardown_thread();
    exit_process(code);
}
