#include "crt.hpp"
#include <xc/elf/link.hpp>
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <new>
#include <utility>

namespace {
using namespace xc;

struct ThreadControl {
    ThreadControl *self;
    Mapping allocation;
};

// The x86-64 thread pointer builtin reads the self pointer at FS:0.
static_assert(offsetof(ThreadControl, self) == 0);

struct ThreadImage {
    const link::Module *modules;
    usize count;
    u64 offset, length, alignment;
};

constinit link::Module executable{};
constinit ThreadImage image{};
constinit thread_local Rings local_rings{};
} // namespace

Status xc::crt::prepare_tls(const abi::TlsImage &main, const link::Context *graph) {
    link::Layout layout;
    if (graph) {
        for (usize i = 0; i < graph->count; ++i) {
            const auto &module = graph->modules[i];
            u64 offset;
            if (!layout.add(module.tls, offset) || offset != module.offset)
                return Status::bad_image;
        }
    } else {
        executable.tls = main;
        if (!layout.add(main, executable.offset))
            return Status::bad_image;
    }

    // All threads use the same variant II layout. The interpreter seals its
    // module records before entry. A static executable supplies one record.
    if (layout.bytes > ~u64{} - (layout.alignment - 1))
        return Status::too_large;
    const auto offset = align_up(layout.bytes, layout.alignment);
    if (offset > ~u64{} - sizeof(ThreadControl) - (page_size - 1))
        return Status::too_large;
    image = {graph ? graph->modules : &executable, graph ? graph->count : 1, offset,
             align_up(offset + sizeof(ThreadControl)), max(page_size, layout.alignment)};
    return Status::ok;
}

Status xc::crt::install_tls(Rings rings) {
    auto memory = Mapping::create({.length = image.length, .alignment = image.alignment});
    if (!memory)
        return memory.error();
    const auto tp = memory->address() + image.offset;
    for (usize i = 0; i < image.count; ++i) {
        const auto &m = image.modules[i];
        if (m.tls.initialized)
            memcpy(reinterpret_cast<void *>(tp - m.offset),
                   reinterpret_cast<const void *>(m.tls.address), m.tls.initialized);
        // Anonymous pages already contain zeros, including the TLS BSS.
    }
    if (auto status = set_thread_pointer(tp); status != Status::ok)
        return status;
    auto *control = reinterpret_cast<ThreadControl *>(tp);
    ::new (control) ThreadControl{control, std::move(*memory)};
    local_rings = rings;
    return Status::ok;
}

void xc::crt::release_tls() {
    // Move ownership off the mapping before destroying the control block.
    auto *control = static_cast<ThreadControl *>(__builtin_thread_pointer());
    auto allocation = std::move(control->allocation);
    control->~ThreadControl();
    if (set_thread_pointer(0) != Status::ok)
        __builtin_trap();
}

Rings xc::current_rings() {
    return local_rings;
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
