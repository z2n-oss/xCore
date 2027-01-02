#pragma once
#include <xc/base.hpp>

namespace xc::elf {
inline constexpr u16 executable = 2, shared = 3;

struct Header {
    u8 ident[16];
    u16 type, machine;
    u32 version;
    u64 entry, phoff, shoff;
    u32 flags;
    u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct Segment {
    u32 type, flags;
    u64 offset, vaddr, paddr, filesz, memsz, align;
    static constexpr u32 exec = 1, write = 2, read = 4;
    static constexpr u32 load = 1, dynamic = 2, interp = 3, phdr = 6, tls = 7;
    static constexpr u32 unwind = 0x6474e550, stack = 0x6474e551, relro = 0x6474e552;

    bool fits(Bytes file, u64 limit) const {
        return filesz <= memsz && file.contains(offset, filesz) && vaddr < limit &&
               memsz <= limit - vaddr && !(align & (align - 1));
    }

    // Separate page ownership keeps zero fill and W^X unambiguous.
    // A segment may begin partway through its first page.
    bool mappable(u64 first) const {
        const auto alignment = max(page_size, align);
        return align_down(vaddr) >= first && vaddr % alignment == offset % alignment &&
               (flags & read) && (flags & (write | exec)) != (write | exec);
    }

    bool contains_entry(u64 entry) const {
        return (flags & exec) && entry >= vaddr && entry - vaddr < filesz;
    }
};

static_assert(sizeof(Header) == 64 && sizeof(Segment) == 56);

// Borrow the immutable file. A profile must check its segments before
// visiting their initialization bytes.
class Headers {
    const u8 *data_{};
    const Segment *segments_{};

  public:
    bool parse(Bytes file) {
        if (!file.data || !file.contains(0, sizeof(Header)) ||
            reinterpret_cast<usize>(file.data) % alignof(Header))
            return false;
        const auto &h = *reinterpret_cast<const Header *>(file.data);
        constexpr u8 magic[] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
        for (usize i = 0; i < sizeof(magic); ++i)
            if (h.ident[i] != magic[i])
                return false;
        if ((h.type != executable && h.type != shared) || h.machine != 62 || h.version != 1 ||
            h.ehsize != sizeof(h) || h.phentsize != sizeof(Segment) || !h.phnum ||
            h.phoff % alignof(Segment) || !file.contains(h.phoff, h.phnum * sizeof(Segment)))
            return false;
        data_ = file.data;
        segments_ = reinterpret_cast<const Segment *>(file.data + h.phoff);
        return true;
    }

    const Header &header() const { return *reinterpret_cast<const Header *>(data_); }

    const Segment &operator[](usize i) const { return segments_[i]; }

    const u8 *source(const Segment &s) const { return data_ + s.offset; }

    bool load(auto &&emit) const {
        for (usize i = 0; i < header().phnum; ++i) {
            const auto &s = segments_[i];
            if (s.type == Segment::load && s.memsz && !emit(s, source(s)))
                return false;
        }
        return true;
    }
};
} // namespace xc::elf
