#pragma once
#include <xc/base.hpp>

namespace xc::boot {
struct Entry {
    char name[32];
    u64 offset;
    u64 size;
};

// XCA2 is a packed directory followed by page-aligned payloads in the
// same order. A view borrows the caller's immutable byte range.
class Archive {
    Bytes bytes_{};
    u32 count_{};

    static int compare(const char *a, usize length, const char *b, usize other) {
        for (usize i = 0; i < min(length, other); ++i)
            if (a[i] != b[i])
                return int(u8(a[i])) - int(u8(b[i]));
        return int(length) - int(other);
    }

  public:
    struct alignas(8) Header {
        static constexpr u32 signature = 0x32414358; // XCA2
        u32 magic{signature}, count{};
    };

    static_assert(sizeof(Header) == 8 && sizeof(Entry) == 48 && sizeof(usize) == 8);

    u32 count() const { return count_; }

    static constexpr usize payload_start(u32 entries) {
        return align_up(sizeof(Header) + sizeof(Entry) * entries);
    }

    // Check the extent before forming a directory pointer. A process
    // resolves only the entries it needs. The boot adapter validates the entire
    // immutable directory before selecting the root executable.
    static Archive view(Bytes bytes) {
        const auto address = reinterpret_cast<usize>(bytes.data);
        if (!address || address % alignof(Header) || bytes.size > ~usize{} - address ||
            bytes.size < sizeof(Header) || bytes.size % page_size)
            return {};
        const auto header = *reinterpret_cast<const Header *>(bytes.data);
        if (header.magic != Header::signature || !header.count ||
            payload_start(header.count) > bytes.size)
            return {};
        Archive result;
        result.bytes_ = bytes;
        result.count_ = header.count;
        return result;
    }

    static Archive view(u64 address, usize size) {
        return view({reinterpret_cast<const u8 *>(address), size});
    }

    struct Item {
        const char *name{};
        usize length{};
        Bytes bytes{};
    };

    Item entry(u32 index) const {
        if (index >= count_)
            return {};
        const auto *data = bytes_.data + sizeof(Header) + index * sizeof(Entry);
        const auto &item = *reinterpret_cast<const Entry *>(data);
        const auto offset = item.offset, size = item.size;
        if (offset < payload_start(count_) || offset % page_size || !bytes_.contains(offset, size))
            return {};
        const auto *name = item.name;
        usize length = 0;
        while (length < sizeof(item.name) && name[length]) {
            if (name[length] == '/')
                return {};
            ++length;
        }
        if (!length || length == sizeof(item.name) ||
            (name[0] == '.' && (length == 1 || (length == 2 && name[1] == '.'))))
            return {};
        return {name, length, {bytes_.data + offset, size}};
    }

    bool valid() const {
        Item previous{};
        for (u32 i = 0; i < count_; ++i) {
            const auto item = entry(i);
            if (!item.name)
                return false;
            if (previous.name &&
                (item.bytes.data < previous.bytes.data + previous.bytes.size ||
                 compare(previous.name, previous.length, item.name, item.length) >= 0))
                return false;
            previous = item;
        }
        return previous.name &&
               align_up(previous.bytes.data - bytes_.data + previous.bytes.size) == bytes_.size;
    }

    i64 find(const char *name, usize size) const {
        if (!name || !size || size >= sizeof(Entry::name))
            return -1;
        u32 first = 0, end = count_;
        while (first < end) {
            const auto middle = first + (end - first) / 2;
            const auto item = entry(middle);
            if (!item.name)
                return -1;
            const auto order = compare(item.name, item.length, name, size);
            if (!order)
                return middle;
            if (order < 0)
                first = middle + 1;
            else
                end = middle;
        }
        return -1;
    }

    // The initial linker namespace accepts bare names and /boot paths.
    i64 find(const char *path) const {
        if (!path)
            return -1;
        if (*path == '/') {
            for (auto ch : "/boot/")
                if (ch && *path++ != ch)
                    return -1;
        }
        usize size = 0;
        while (size < sizeof(Entry::name) && path[size])
            ++size;
        return find(path, size);
    }

    Bytes file(u32 index) const { return entry(index).bytes; }
};
} // namespace xc::boot
