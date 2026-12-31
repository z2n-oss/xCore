#pragma once
#include <xc/base.hpp>

namespace xc::boot {
struct Entry {
    char name[32];
    u64 offset;
    u64 size;
};

struct Archive {
    static constexpr u32 signature = 0x52414358; // XCAR
    static constexpr u32 capacity = 64;
    u32 magic, count;
    Entry entries[capacity];

    bool valid(usize size) const {
        if (size < sizeof(Archive) || magic != signature || count > capacity)
            return false;
        usize next = page_size;
        for (u32 i = 0; i < count; ++i) {
            auto &e = entries[i];
            if (!e.name[0] || e.name[31] || e.offset < next || e.offset % page_size ||
                e.offset > size || e.size > size - e.offset)
                return false;
            next = e.offset + e.size;
        }
        return true;
    }

    // The initial linker namespace consists of the read-only boot files.
    // Match either the bare name or its absolute path under /boot.
    i32 find(const char *path) const {
        if (*path == '/') {
            for (auto ch : "/boot/")
                if (ch && *path++ != ch)
                    return -1;
        }
        for (u32 i = 0; i < count; ++i) {
            const char *s = entries[i].name;
            usize n = 0;
            while (s[n] && s[n] == path[n])
                ++n;
            if (!s[n] && !path[n])
                return i;
        }
        return -1;
    }

    Bytes file(u32 index) const {
        if (index >= count)
            return {};
        auto &e = entries[index];
        return {reinterpret_cast<const u8 *>(this) + e.offset, e.size};
    }
};

static_assert(sizeof(Archive) <= page_size);
} // namespace xc::boot
