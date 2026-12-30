#pragma once
#include <xc/base.hpp>

namespace xc::elf {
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
};

static_assert(sizeof(Header) == 64 && sizeof(Segment) == 56);

// xCore's static images have disjoint, page-aligned load segments.
class Image {
    const Header *header_ = nullptr;
    const Segment *segments_ = nullptr;
    Bytes file_{};
    usize end_ = 0;

  public:
    bool parse(Bytes file, usize first, usize limit) {
        if (!file.contains(0, sizeof(Header)) || reinterpret_cast<usize>(file.data) % 8)
            return false;
        auto &h = *reinterpret_cast<const Header *>(file.data);
        constexpr u8 magic[] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
        for (usize i = 0; i < sizeof(magic); ++i)
            if (h.ident[i] != magic[i])
                return false;
        if (h.type != 2 || h.machine != 62 || h.version != 1 || h.ehsize != sizeof(h) ||
            h.phentsize != sizeof(Segment) || h.phnum > 32 || h.phoff % 8 ||
            !file.contains(h.phoff, h.phnum * sizeof(Segment)))
            return false;
        auto *ph = reinterpret_cast<const Segment *>(file.data + h.phoff);
        usize next = first;
        bool executable = false;
        for (usize i = 0; i < h.phnum; ++i) {
            const auto &s = ph[i];
            if (s.type == 2 || s.type == 3 || s.type == 7)
                return false;
            if (s.type != 1)
                continue;
            if (s.vaddr < next || s.vaddr >= limit || s.vaddr % page_size || s.offset % page_size ||
                s.filesz > s.memsz || s.memsz > limit - s.vaddr ||
                !file.contains(s.offset, s.filesz) || (s.flags & 3) == 3 ||
                !(s.flags & Segment::read))
                return false;
            next = align_up(s.vaddr + s.memsz);
            if (s.flags & Segment::exec && h.entry >= s.vaddr && h.entry - s.vaddr < s.filesz)
                executable = true;
        }
        if (!executable)
            return false;
        header_ = &h;
        segments_ = ph;
        file_ = file;
        end_ = next;
        return true;
    }

    u64 entry() const { return header_->entry; }

    usize limit() const { return end_; }

    template <class F> bool load(F visit) const {
        for (usize i = 0; i < header_->phnum; ++i) {
            const auto &s = segments_[i];
            if (s.type == 1 && s.memsz && !visit(s, file_.data + s.offset))
                return false;
        }
        return true;
    }
};
} // namespace xc::elf
