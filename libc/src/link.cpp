#include "runtime/crt.hpp"
#include <xc/elf/header.hpp>
#include <xc/elf/link.hpp>
#include <link.h>

static_assert(sizeof(Elf64_Phdr) == sizeof(xc::elf::Segment));
static_assert(alignof(Elf64_Phdr) == alignof(xc::elf::Segment));
static_assert(PT_GNU_EH_FRAME == xc::elf::Segment::unwind);

extern "C" int dl_iterate_phdr(int (*visit)(dl_phdr_info *, size_t, void *), void *context) {
    // Modules and archive names stay mapped for the process lifetime.
    // No callback runs under a lock or needs to allocate during unwinding.
    for (const auto &m : xc::crt::loaded_modules()) {
        if (!m.phdr || !m.phnum || m.phnum > UINT16_MAX)
            continue;
        dl_phdr_info info{m.bias, m.name, reinterpret_cast<const Elf64_Phdr *>(m.phdr),
                          Elf64_Half(m.phnum)};
        if (const int result = visit(&info, sizeof(info), context))
            return result;
    }
    return 0;
}
