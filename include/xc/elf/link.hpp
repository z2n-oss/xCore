#pragma once
#include <xc/program.hpp>

namespace xc::link {
using Callback = void (*)();

// Process-local metadata from the interpreter to the native CRT. The first
// module is always the executable. TLS module IDs start at one.
struct Module {
    abi::TlsImage tls;
    u64 offset;
    Callback init, fini;
    Callback *initializers, *finalizers;
    usize init_count, fini_count;
    const char *name;
    u64 bias, phdr;
    u32 phnum;
};

struct Context {
    Module *modules;
    const u32 *order;
    usize count;
};

// Variant II blocks grow down from an aligned thread pointer. Each initial
// image preserves the virtual address residue required by its PT_TLS.
struct Layout {
    u64 bytes{};
    u64 alignment{alignof(void *)};

    bool add(const abi::TlsImage &image, u64 &offset) {
        if (!image.size) {
            offset = bytes;
            return image.initialized == 0;
        }
        const u64 a = image.alignment;
        if (!a || (a & (a - 1)) || image.initialized > image.size)
            return false;
        const u64 residue = image.address % a;
        if (image.size > ~u64{} - bytes || a - 1 > ~u64{} - (bytes + image.size) ||
            residue > ~u64{} - (bytes + image.size + a - 1))
            return false;
        bytes = align_up(bytes + image.size + residue, a) - residue;
        alignment = max(alignment, a);
        offset = bytes;
        return true;
    }
};
} // namespace xc::link
