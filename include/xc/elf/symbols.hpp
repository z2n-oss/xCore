#pragma once
#include <xc/elf/dynamic.hpp>
#include <xc/text.hpp>

namespace xc::elf {
// Symbol-table bounds come from either ELF hash format. Every lookup also
// has a finite step count, including when a file contains a cyclic chain.
class Symbols {
    Bytes strings_{};
    const Symbol *symbols_{};
    const u32 *buckets_{}, *chains_{};
    usize count_{}, bucket_count_{};
    u32 first_hashed_{};
    bool gnu_{};

    bool read_sysv(Bytes table) {
        if (table.size < 2 * sizeof(u32) || reinterpret_cast<usize>(table.data) % alignof(u32))
            return false;
        const auto *words = reinterpret_cast<const u32 *>(table.data);
        bucket_count_ = words[0];
        count_ = words[1];
        if (!bucket_count_ || !count_ || table.size / sizeof(u32) < 2 + bucket_count_ + count_)
            return false;
        buckets_ = words + 2;
        chains_ = buckets_ + bucket_count_;
        return true;
    }

    bool read_gnu(Bytes table) {
        if (table.size < 4 * sizeof(u32) || reinterpret_cast<usize>(table.data) % alignof(u32))
            return false;
        gnu_ = true;
        const auto *words = reinterpret_cast<const u32 *>(table.data);
        bucket_count_ = words[0];
        first_hashed_ = words[1];
        const usize filter_words = words[2];
        const auto start = 4 + filter_words * 2;
        const auto total = table.size / sizeof(u32);
        if (!bucket_count_ || !filter_words || !first_hashed_ || total < start + bucket_count_)
            return false;
        buckets_ = words + start;
        chains_ = buckets_ + bucket_count_;
        // GNU buckets refer to runs of symbols sorted by bucket. The final
        // run ends at a chain word whose low bit is set.
        usize last = 0;
        for (usize i = 0; i < bucket_count_; ++i) {
            if (buckets_[i] && buckets_[i] < first_hashed_)
                return false;
            last = max(last, buckets_[i]);
        }
        count_ = first_hashed_;
        if (!last)
            return true;
        const auto available = total - start - bucket_count_;
        for (usize i = last - first_hashed_; i < available; ++i) {
            if (chains_[i] & 1) {
                count_ = first_hashed_ + i + 1;
                return true;
            }
        }
        return false;
    }

    static u32 sysv_hash(const char *name) {
        u32 h = 0;
        while (*name) {
            h = (h << 4) + u8(*name++);
            const auto high = h & 0xf0000000;
            h ^= high >> 24;
            h &= ~high;
        }
        return h;
    }

    static u32 gnu_hash(const char *name) {
        u32 h = 5381;
        while (*name)
            h = h * 33 + u8(*name++);
        return h;
    }

  public:
    bool parse(const Image &image, const Dynamic &dynamic) {
        *this = {};
        if (!dynamic.has(Tag::strings) || !dynamic.has(Tag::symbols) ||
            dynamic.value(Tag::symbol_size) != sizeof(Symbol))
            return false;
        strings_ = image.bytes_at(dynamic.value(Tag::strings));
        const auto size = dynamic.value(Tag::strings_size);
        if (!size || size > strings_.size || strings_.data[0] || strings_.data[size - 1])
            return false;
        strings_.size = size;
        if (dynamic.has(Tag::hash)) {
            if (!read_sysv(image.bytes_at(dynamic.value(Tag::hash))))
                return false;
        } else if (!dynamic.has(Tag::gnu_hash) ||
                   !read_gnu(image.bytes_at(dynamic.value(Tag::gnu_hash)))) {
            return false;
        }
        const auto table = image.bytes_at(dynamic.value(Tag::symbols));
        if (table.size / sizeof(Symbol) < count_ ||
            reinterpret_cast<usize>(table.data) % alignof(Symbol))
            return false;
        symbols_ = reinterpret_cast<const Symbol *>(table.data);
        for (usize i = 0; i < count_; ++i)
            if (symbols_[i].name >= strings_.size)
                return false;
        return true;
    }

    const char *string(u64 offset) const {
        if (!strings_.data || offset >= strings_.size)
            return nullptr;
        return reinterpret_cast<const char *>(strings_.data + offset);
    }

    const Symbol *at(u32 index) const { return index < count_ ? &symbols_[index] : nullptr; }

    const Symbol *find(const char *name) const {
        const auto hash = gnu_ ? gnu_hash(name) : sysv_hash(name);
        usize index = buckets_[hash % bucket_count_];
        for (usize steps = 0; index && index < count_ && steps < count_; ++steps) {
            if (index < first_hashed_)
                return nullptr;
            const auto &s = symbols_[index];
            const auto chain = chains_[index - first_hashed_];
            const auto visibility = s.visibility & 3;
            if ((!gnu_ || (chain | 1) == (hash | 1)) && s.section &&
                (s.binding() == 1 || s.binding() == 2) && (visibility == 0 || visibility == 3) &&
                equal(string(s.name), name))
                return &s;
            if (gnu_ && (chain & 1))
                break;
            index = gnu_ ? index + 1 : chain;
        }
        return nullptr;
    }
};
} // namespace xc::elf
