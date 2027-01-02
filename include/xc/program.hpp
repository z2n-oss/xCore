#pragma once
#include <xc/abi.hpp>
#include <xc/text.hpp>

namespace xc::abi {
struct TlsImage {
    u64 address, initialized, size, alignment;
};

inline constexpr usize max_args = page_size;
inline constexpr usize max_directory = page_size;

// A private convention between the program builder, interpreter and CRT.
// Two terminated strings, when present, immediately follow this header.
// Their lengths include the terminators. No pointers cross address spaces.
struct Startup {
    u64 load_bias, entry, phdr;
    u64 interpreter_bias;
    u32 phnum, phentsize, image;
    u16 creation_mask{0022};
    TlsImage tls;
    char name[32];
    u16 argument_bytes, directory_bytes;

    const char *arguments() const {
        return argument_bytes ? reinterpret_cast<const char *>(this + 1) : "";
    }

    const char *directory() const {
        return directory_bytes ? reinterpret_cast<const char *>(this + 1) + argument_bytes : "/";
    }

    bool valid(u32 bytes) const {
        const auto terminated = [](const char *p, usize n) {
            return !n || detail::bounded_length(p, n) == n - 1;
        };
        return bytes == sizeof(*this) + argument_bytes + directory_bytes &&
               argument_bytes <= max_args && directory_bytes <= max_directory &&
               name[sizeof(name) - 1] == 0 && terminated(arguments(), argument_bytes) &&
               terminated(directory(), directory_bytes) && *directory() == '/';
    }
};

struct EntryPage {
    Initial system;
    Startup program;
};

static_assert(offsetof(EntryPage, program) == sizeof(Initial) && sizeof(EntryPage) <= page_size);
} // namespace xc::abi

namespace xc {
// Process-local storage initialized before any module constructors.
// Threads share the mask. Fork inherits a private snapshot.
[[nodiscard]] const char *working_directory();
[[nodiscard]] u16 file_creation_mask();
u16 set_file_creation_mask(u16 mask);
} // namespace xc
