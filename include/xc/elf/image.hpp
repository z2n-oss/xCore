#pragma once
#include <xc/program.hpp>
#include <xc/elf/format.hpp>

namespace xc::elf {
constexpr Access segment_access(const Segment &segment) {
    return segment.flags & Segment::exec    ? Access::read_execute
           : segment.flags & Segment::write ? Access::read_write
                                            : Access::read;
}

inline abi::TlsImage tls_image(const Image &image, u64 bias) {
    if (const auto *tls = image.tls())
        return {bias + tls->vaddr, tls->filesz, tls->memsz, max(tls->align, 1)};
    return {};
}

template <class F> bool seal_relro(const Image &image, u64 bias, F protect) {
    const auto *relro = image.relro();
    if (!relro || !relro->memsz)
        return true;
    const auto first = align_down(relro->vaddr);
    const auto limit = align_up(relro->vaddr + relro->memsz);
    return protect(bias + first, limit - first, Access::read);
}
} // namespace xc::elf
