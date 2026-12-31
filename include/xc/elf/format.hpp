#pragma once
#include <xc/base.hpp>

namespace xc::elf {
inline constexpr u16 executable = 2, shared = 3;
enum class Role { kernel, program, interpreter, library };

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
    static constexpr u32 load = 1, dynamic = 2, interp = 3, tls = 7;
    static constexpr u32 stack = 0x6474e551, relro = 0x6474e552;
};

static_assert(sizeof(Header) == 64 && sizeof(Segment) == 56);

// Immutable, file-relative ELF view. It deliberately knows nothing about
// address-space allocation, page-table encoding or boot file names.
class Image {
    const Header *header_{};
    const Segment *segments_{};
    const Segment *dynamic_{}, *tls_{}, *relro_{}, *stack_{};
    const char *interpreter_{};
    Bytes file_{};
    u64 begin_{}, end_{}, alignment_{page_size};

    bool backed(const Segment &segment) const {
        if (!segment.filesz)
            return true;
        const auto bytes = bytes_at(segment.vaddr);
        return bytes.size >= segment.filesz && bytes.data == file_.data + segment.offset;
    }

    bool inspect(Bytes file, u64 first, u64 limit, Role role) {
        if (!file.data || !file.contains(0, sizeof(Header)) ||
            reinterpret_cast<usize>(file.data) % 8 || first >= limit || (first | limit) % page_size)
            return false;
        const auto &h = *reinterpret_cast<const Header *>(file.data);
        constexpr u8 magic[] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
        for (usize i = 0; i < sizeof(magic); ++i)
            if (h.ident[i] != magic[i])
                return false;
        if ((h.type != executable && h.type != shared) || h.machine != 62 || h.version != 1 ||
            h.ehsize != sizeof(h) || h.phentsize != sizeof(Segment) || !h.phnum || h.phoff % 8 ||
            !file.contains(h.phoff, h.phnum * sizeof(Segment)) ||
            (role == Role::kernel && h.type != executable) ||
            (role == Role::library && h.type != shared))
            return false;
        if (h.type == shared)
            first = 0;
        file_ = file;
        header_ = &h;
        segments_ = reinterpret_cast<const Segment *>(file.data + h.phoff);
        begin_ = limit;
        bool entry_valid = false;
        for (usize i = 0; i < h.phnum; ++i) {
            const auto &s = segments_[i];
            if (s.type == Segment::interp) {
                if (interpreter_ || role != Role::program || s.filesz < 2 ||
                    !file.contains(s.offset, s.filesz))
                    return false;
                interpreter_ = reinterpret_cast<const char *>(file.data + s.offset);
                for (usize j = 0; j < s.filesz; ++j)
                    if ((interpreter_[j] == 0) != (j + 1 == s.filesz))
                        return false;
                continue;
            }
            if (s.type == Segment::stack) {
                if (stack_ || s.flags & Segment::exec || s.memsz >= limit)
                    return false;
                stack_ = &s;
                continue;
            }
            if (s.type != Segment::load && s.type != Segment::dynamic && s.type != Segment::tls &&
                s.type != Segment::relro)
                continue;
            if (s.filesz > s.memsz || !file.contains(s.offset, s.filesz) || s.vaddr >= limit ||
                s.memsz > limit - s.vaddr || (s.align && (s.align & (s.align - 1))))
                return false;
            if (s.type == Segment::dynamic) {
                if (role == Role::kernel || dynamic_ || s.offset % 8 || !s.filesz || s.filesz % 16)
                    return false;
                dynamic_ = &s;
            } else if (s.type == Segment::tls) {
                if (role == Role::kernel || tls_ || s.align >= limit)
                    return false;
                // The CRT computes the static TLS block from the relocated
                // template address. Preserve its link-time alignment residue.
                if (s.memsz)
                    alignment_ = max(alignment_, s.align);
                tls_ = &s;
            } else if (s.type == Segment::relro) {
                if (relro_)
                    return false;
                relro_ = &s;
            } else if (s.memsz) {
                const auto page = align_down(s.vaddr);
                const auto alignment = max(page_size, s.align);
                // Segments may start anywhere in a page. Separate page
                // ownership keeps zero fill and W^X unambiguous.
                if (page < first || page < end_ || s.vaddr % alignment != s.offset % alignment ||
                    !(s.flags & Segment::read) || (s.flags & 3) == 3 ||
                    (role == Role::kernel && s.vaddr != page))
                    return false;
                begin_ = min(begin_, page);
                end_ = align_up(s.vaddr + s.memsz);
                alignment_ = max(alignment_, alignment);
                if (s.flags & Segment::exec && h.entry >= s.vaddr && h.entry - s.vaddr < s.filesz)
                    entry_valid = true;
            }
        }
        if (!end_ || (role != Role::library && !entry_valid) ||
            ((role == Role::library || interpreter_) && !dynamic_) ||
            (dynamic_ && !backed(*dynamic_)) || (tls_ && !backed(*tls_)))
            return false;
        if (relro_ && relro_->memsz &&
            (align_down(relro_->vaddr) < begin_ || relro_->vaddr + relro_->memsz > end_))
            return false;
        return true;
    }

  public:
    bool parse(Bytes file, u64 first, u64 limit, Role role = Role::kernel) {
        Image next;
        if (!next.inspect(file, first, limit, role))
            return false;
        *this = next;
        return true;
    }

    bool parse_user(Bytes file, Role role = Role::program) {
        return parse(file, page_size, 1ull << 47, role);
    }

    const Header &header() const { return *header_; }

    const Segment *dynamic() const { return dynamic_; }

    const Segment *tls() const { return tls_; }

    const Segment *relro() const { return relro_; }

    const char *interpreter() const { return interpreter_; }

    u64 stack_size() const { return stack_ ? stack_->memsz : 0; }

    u64 entry() const { return header_->entry; }

    bool relocatable() const { return header_->type == shared; }

    u64 first() const { return begin_; }

    u64 limit() const { return end_; }

    u64 span() const { return end_ - begin_; }

    u64 alignment() const { return alignment_; }

    template <class F> bool load(F visit) const {
        for (usize i = 0; i < header_->phnum; ++i) {
            const auto &s = segments_[i];
            if (s.type == Segment::load && s.memsz && !visit(s, file_.data + s.offset))
                return false;
        }
        return true;
    }

    Bytes bytes_at(u64 address) const {
        Bytes result{};
        load([&](const Segment &s, const u8 *data) {
            if (address < s.vaddr || address - s.vaddr >= s.filesz)
                return true;
            auto offset = address - s.vaddr;
            result = {data + offset, s.filesz - offset};
            return false;
        });
        return result;
    }

    bool contains(u64 address, u64 size, u32 flags = 0) const {
        return !load([&](const Segment &s, const u8 *) {
            return (s.flags & flags) != flags || address < s.vaddr || size > s.memsz ||
                   address - s.vaddr > s.memsz - size;
        });
    }

    u64 phdr(u64 bias) const {
        u64 result{};
        load([&](const Segment &s, const u8 *) {
            const usize size = header_->phnum * sizeof(Segment);
            if (s.offset > header_->phoff || size > s.filesz ||
                header_->phoff - s.offset > s.filesz - size)
                return true;
            result = bias + s.vaddr + (header_->phoff - s.offset);
            return false;
        });
        return result;
    }
};
} // namespace xc::elf
