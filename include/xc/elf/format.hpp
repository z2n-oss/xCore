#pragma once
#include <xc/elf/header.hpp>

namespace xc::elf {
enum class Role { kernel, program, interpreter, library };

// Immutable, file-relative ELF view. It deliberately knows nothing about
// address-space allocation, page-table encoding or boot file names.
class Image {
    Headers headers_{};
    const Segment *dynamic_{}, *tls_{}, *relro_{}, *stack_{};
    const char *interpreter_{};
    u64 begin_{}, end_{}, alignment_{page_size};

    bool backed(const Segment &segment) const {
        if (!segment.filesz)
            return true;
        const auto bytes = bytes_at(segment.vaddr);
        return bytes.size >= segment.filesz && bytes.data == headers_.source(segment);
    }

    bool inspect(Bytes file, u64 first, u64 limit, Role role) {
        if (first >= limit || (first | limit) % page_size || !headers_.parse(file))
            return false;
        const auto &h = header();
        if ((role == Role::kernel && h.type != executable) ||
            (role == Role::library && h.type != shared))
            return false;
        if (h.type == shared)
            first = 0;
        begin_ = limit;
        bool entry_valid = false;
        const Segment *table{}, *unwind{};
        for (usize i = 0; i < h.phnum; ++i) {
            const auto &s = headers_[i];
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
            if (s.type == Segment::phdr || s.type == Segment::unwind) {
                auto &slot = s.type == Segment::phdr ? table : unwind;
                if (slot || !s.fits(file, limit) || !s.filesz || s.memsz != s.filesz)
                    return false;
                slot = &s;
                continue;
            }
            if (s.type != Segment::load && s.type != Segment::dynamic && s.type != Segment::tls &&
                s.type != Segment::relro)
                continue;
            if (!s.fits(file, limit))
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
                if (!s.mappable(max(first, end_)) || (role == Role::kernel && s.vaddr != page))
                    return false;
                begin_ = min(begin_, page);
                end_ = align_up(s.vaddr + s.memsz);
                alignment_ = max(alignment_, s.align);
                entry_valid |= s.contains_entry(h.entry);
            }
        }
        if (!end_ || (role != Role::library && !entry_valid) ||
            ((role == Role::library || interpreter_) && !dynamic_) ||
            (dynamic_ && !backed(*dynamic_)) || (tls_ && !backed(*tls_)))
            return false;
        // Runtime readers borrow the mapped program headers. Never expose
        // a table outside a read-only load or an unbacked unwind index.
        if (table && (table->offset != h.phoff || table->filesz != h.phnum * sizeof(Segment) ||
                      !backed(*table) || contains(table->vaddr, table->memsz, Segment::write)))
            return false;
        if (unwind && (!phdr(0) || unwind->filesz < 4 || !backed(*unwind) ||
                       contains(unwind->vaddr, unwind->memsz, Segment::write)))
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

    const Header &header() const { return headers_.header(); }

    const Segment *dynamic() const { return dynamic_; }

    const Segment *tls() const { return tls_; }

    const Segment *relro() const { return relro_; }

    const char *interpreter() const { return interpreter_; }

    u64 stack_size() const { return stack_ ? stack_->memsz : 0; }

    u64 entry() const { return header().entry; }

    bool relocatable() const { return header().type == shared; }

    u64 first() const { return begin_; }

    u64 limit() const { return end_; }

    u64 span() const { return end_ - begin_; }

    u64 alignment() const { return alignment_; }

    template <class F> bool load(F visit) const { return headers_.load(visit); }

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
            const usize size = header().phnum * sizeof(Segment);
            if ((s.flags & Segment::write) || s.offset > header().phoff || size > s.filesz ||
                header().phoff - s.offset > s.filesz - size)
                return true;
            result = bias + s.vaddr + (header().phoff - s.offset);
            return false;
        });
        return result;
    }
};
} // namespace xc::elf
