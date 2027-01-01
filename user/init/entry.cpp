#include "runtime/crt.hpp"
#include <xc/elf/header.hpp>
#include <xc/objects.hpp>

using namespace xc;

// The static root owns this linker-provided header. Only its own
// image needs a bootstrap path. Normal programs receive context bytes.
extern "C" const elf::Header __ehdr_start;

extern "C" [[noreturn]] void _root(const abi::Initial *system, abi::Submissions *sq,
                                   const abi::Completions *cq) {
    using elf::Segment;
    const auto &header = __ehdr_start;
    const auto *segments =
        reinterpret_cast<const Segment *>(detail::address(&header) + header.phoff);
    abi::Startup program{};
    for (usize i = 0; i < header.phnum; ++i) {
        const auto &s = segments[i];
        if (s.type == Segment::tls)
            program.tls = {s.vaddr, s.filesz, s.memsz, max(s.align, 1)};
        if (s.type == Segment::relro && s.memsz) {
            const auto base = align_down(s.vaddr);
            if (seal_range(base, align_up(s.vaddr + s.memsz) - base, Access::read) != Status::ok)
                exit_process(126);
        }
    }
    crt::enter(*system, program, {sq, cq}, nullptr);
}
