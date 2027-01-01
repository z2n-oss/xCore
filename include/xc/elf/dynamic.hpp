#pragma once
#include <xc/elf/format.hpp>
#include <xc/memory.hpp>
#include <bit>

namespace xc::elf {
enum class Tag : u64 {
    end = 0,
    needed = 1,
    plt_size = 2,
    hash = 4,
    strings = 5,
    symbols = 6,
    rela = 7,
    rela_size = 8,
    rela_entry = 9,
    strings_size = 10,
    symbol_size = 11,
    init = 12,
    fini = 13,
    soname = 14,
    rel = 17,
    rel_size = 18,
    plt_kind = 20,
    textrel = 22,
    jmprel = 23,
    init_array = 25,
    fini_array = 26,
    init_size = 27,
    fini_size = 28,
    flags = 30,
    preinit_array = 32,
    preinit_size = 33,
    relr_size = 35,
    relr = 36,
    relr_entry = 37,
    gnu_hash = 0x6ffffef5,
    versym = 0x6ffffff0,
    verneed = 0x6ffffffe
};

struct DynamicEntry {
    Tag tag;
    u64 value;
};

enum class Relocation : u32 {
    none = 0,
    absolute = 1,
    pc32 = 2,
    global = 6,
    jump_slot = 7,
    relative = 8,
    word32 = 10,
    signed32 = 11,
    module = 16,
    dynamic_tls = 17,
    static_tls = 18,
    size64 = 33
};

struct Rela {
    u64 offset, info;
    i64 addend;

    Relocation type() const { return Relocation(u32(info)); }

    u32 symbol() const { return u32(info >> 32); }
};

struct Symbol {
    u32 name;
    u8 info, visibility;
    u16 section;
    u64 value, size;

    u8 binding() const { return info >> 4; }

    u8 type() const { return info & 15; }
};

static_assert(sizeof(Rela) == 24 && sizeof(Symbol) == 24 && sizeof(DynamicEntry) == 16);

// Dynamic entries and relocations are read from the immutable file even
// while their destinations in the new process are being changed.
class Dynamic {
    const DynamicEntry *entries_{};
    usize count_{};
    const Rela *rela_{}, *plt_{};
    const u64 *relr_{};
    usize rela_count_{}, plt_count_{}, relr_count_{};

    template <class T>
    bool table(const Image &image, Tag start, Tag size, const T *&data, usize &count) {
        const auto bytes = value(size);
        if (!bytes)
            return true;
        if (!has(start) || bytes % sizeof(T))
            return false;
        const auto file = image.bytes_at(value(start));
        if (!file.data || file.size < bytes || reinterpret_cast<usize>(file.data) % alignof(T))
            return false;
        data = reinterpret_cast<const T *>(file.data);
        count = bytes / sizeof(T);
        return true;
    }

  public:
    bool parse(const Image &image) {
        *this = {};
        auto *segment = image.dynamic();
        if (!segment)
            return true;
        const auto bytes = image.bytes_at(segment->vaddr);
        if (!bytes.data || bytes.size < segment->filesz ||
            reinterpret_cast<usize>(bytes.data) % alignof(DynamicEntry))
            return false;
        entries_ = reinterpret_cast<const DynamicEntry *>(bytes.data);
        const auto limit = segment->filesz / sizeof(DynamicEntry);
        while (count_ < limit && entries_[count_].tag != Tag::end)
            ++count_;
        if (count_ == limit || has(Tag::textrel) || (value(Tag::flags) & 4) ||
            value(Tag::rel_size) || has(Tag::verneed) || has(Tag::versym) ||
            (value(Tag::rela_size) && value(Tag::rela_entry) != sizeof(Rela)) ||
            (value(Tag::plt_size) && value(Tag::plt_kind) != u64(Tag::rela)) ||
            (value(Tag::relr_size) && value(Tag::relr_entry) != sizeof(u64)))
            return false;
        return table(image, Tag::rela, Tag::rela_size, rela_, rela_count_) &&
               table(image, Tag::jmprel, Tag::plt_size, plt_, plt_count_) &&
               table(image, Tag::relr, Tag::relr_size, relr_, relr_count_);
    }

    bool has(Tag tag) const {
        for (usize i = 0; i < count_; ++i)
            if (entries_[i].tag == tag)
                return true;
        return false;
    }

    u64 value(Tag tag) const {
        for (usize i = 0; i < count_; ++i)
            if (entries_[i].tag == tag)
                return entries_[i].value;
        return 0;
    }

    bool next_dependency(usize &cursor, u64 &name) const {
        while (cursor < count_) {
            const auto &entry = entries_[cursor++];
            if (entry.tag == Tag::needed) {
                name = entry.value;
                return true;
            }
        }
        return false;
    }

    template <class F> bool relocations(F visit) const {
        for (usize i = 0; i < rela_count_; ++i)
            if (rela_[i].type() != Relocation::none && !visit(rela_[i]))
                return false;
        for (usize i = 0; i < plt_count_; ++i)
            if (plt_[i].type() != Relocation::none && !visit(plt_[i]))
                return false;
        return true;
    }

    // RELR encodes a direct address followed by zero or more 63-bit maps.
    template <class F> bool packed(F visit) const {
        u64 cursor{};
        for (usize i = 0; i < relr_count_; ++i) {
            const u64 entry = relr_[i];
            if (!(entry & 1)) {
                if (entry > ~u64{} - 8 || entry < cursor || !visit(entry))
                    return false;
                cursor = entry + 8;
                continue;
            }
            if (!cursor || cursor > ~u64{} - 63 * 8)
                return false;
            for (u64 mask = entry >> 1; mask; mask &= mask - 1)
                if (!visit(cursor + 8 * std::countr_zero(mask)))
                    return false;
            cursor += 63 * 8;
        }
        return true;
    }
};
} // namespace xc::elf
