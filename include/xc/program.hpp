#pragma once
#include <xc/abi.hpp>

namespace xc::abi {
struct TlsImage {
    u64 address, initialized, size, alignment;
};

// Private conventions between the native program builder, interpreter
// and runtime. Only the prefix of the entry page comes from the kernel.
struct Startup {
    u64 load_bias, entry, phdr;
    u64 interpreter_bias;
    u32 phnum, phentsize, image;
    TlsImage tls;
    char name[32];
    char args[max_args];
};

struct EntryPage {
    Initial system;
    Startup program;
};

static_assert(offsetof(EntryPage, program) == sizeof(Initial) && sizeof(EntryPage) <= page_size);
} // namespace xc::abi
