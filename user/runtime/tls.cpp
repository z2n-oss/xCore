#include "crt.hpp"
#include <xc/elf/link.hpp>
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <memory>
#include <utility>

namespace {
using namespace xc;

struct ThreadControl {
    detail::ThreadHeader header;
    Mapping allocation;
};

// The x86-64 thread pointer builtin reads the self pointer at FS:0.
static_assert(offsetof(ThreadControl, header) == 0);

struct ThreadImage {
    const link::Module *modules;
    usize count;
    u64 offset;
    abi::ThreadStorage storage;
};

constinit link::Module executable{};
constinit ThreadImage image{};
} // namespace

std::span<const xc::link::Module> xc::crt::loaded_modules() {
    return {image.modules, image.count};
}

Status xc::crt::prepare_modules(const abi::Startup &main, const link::Context *graph) {
    link::Layout layout;
    if (graph) {
        for (usize i = 0; i < graph->count; ++i) {
            const auto &module = graph->modules[i];
            u64 offset;
            if (!layout.add(module.tls, offset) || offset != module.offset)
                return Status::bad_image;
        }
    } else {
        executable.tls = main.tls;
        executable.name = main.name;
        executable.bias = main.load_bias;
        executable.phdr = main.phdr;
        executable.phnum = main.phnum;
        if (!layout.add(main.tls, executable.offset))
            return Status::bad_image;
    }

    // All threads use the same variant II layout. The interpreter seals its
    // module records before entry. A static executable supplies one record.
    if (layout.bytes > ~u64{} - (layout.alignment - 1))
        return Status::too_large;
    const auto offset = align_up(layout.bytes, layout.alignment);
    if (offset > ~u64{} - sizeof(ThreadControl) - (page_size - 1))
        return Status::too_large;
    image = {graph ? graph->modules : &executable,
             graph ? graph->count : 1,
             offset,
             {align_up(offset + sizeof(ThreadControl)), max(page_size, layout.alignment)}};
    return Status::ok;
}

i64 xc::detail::create_thread(u64 entry, u64 argument, u64 mask, u64 placement) {
    return invoke(abi::Call::thread_create, entry, argument, mask, placement, image.storage.length,
                  image.storage.alignment);
}

Status xc::crt::install_tls(Rings rings, u64 storage) {
    Mapping allocation;
    if (!storage) {
        // The initial thread learns the template size only after linking.
        auto memory =
            Mapping::create({.length = image.storage.length, .alignment = image.storage.alignment});
        if (!memory)
            return memory.error();
        storage = memory->address();
        allocation = std::move(*memory);
    }
    const auto tp = storage + image.offset;
    for (usize i = 0; i < image.count; ++i) {
        const auto &m = image.modules[i];
        if (m.tls.initialized)
            memcpy(reinterpret_cast<void *>(tp - m.offset),
                   reinterpret_cast<const void *>(m.tls.address), m.tls.initialized);
        // Anonymous pages already contain zeros, including the TLS BSS.
    }
    if (environment().fsgsbase)
        asm volatile("wrfsbase %0" ::"r"(tp) : "memory");
    else if (auto status = set_thread_pointer(tp); status != Status::ok)
        return status;
    auto *control = reinterpret_cast<ThreadControl *>(tp);
    std::construct_at(control, detail::ThreadHeader{control, rings}, std::move(allocation));
    return Status::ok;
}

[[noreturn]] void xc::crt::finish_thread(u64 value) {
    drain_thread_callbacks();
    // The initial thread has a separately owned mapping. All workers
    // have kernel-reserved storage. Commit disposal only with exit.
    const auto &allocation = static_cast<ThreadControl *>(__builtin_thread_pointer())->allocation;
    if (detail::invoke(abi::Call::thread_exit, value, 0, abi::thread_keep_last,
                       allocation.address(), allocation.size(), 0))
        exit_process(125);
    finish(0);
}

void xc::crt::release_tls() {
    // Move ownership off the mapping before destroying the control block.
    auto *control = static_cast<ThreadControl *>(__builtin_thread_pointer());
    auto allocation = std::move(control->allocation);
    std::destroy_at(control);
    // Worker storage stays mapped until kernel retirement. The only
    // remaining operation on this thread is its exit syscall.
    if (allocation && set_thread_pointer(0) != Status::ok)
        __builtin_trap();
}

extern "C" void *__tls_get_addr(const u64 *index) {
    const auto id = index[0];
    if (!id || id > image.count)
        __builtin_trap();
    const auto &m = image.modules[id - 1];
    if (index[1] > m.tls.size)
        __builtin_trap();
    return reinterpret_cast<void *>(detail::address(__builtin_thread_pointer()) - m.offset +
                                    index[1]);
}
