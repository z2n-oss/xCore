#pragma once
#include <xc/boot.hpp>
#include <xc/elf.hpp>

namespace kernel::vm {
using namespace xc;
inline constexpr u64 user_min = 0x400000, image_end = 0x4000000, user_end = 1ull << 47;
inline constexpr u64 startup = 0x10000000, archive_base = 0x20000000;
inline constexpr u64 mapping_base = 0x100000000, mapping_stride = 8 << 20;
inline constexpr usize stack_pages = 16;

constexpr u64 stack_top(unsigned slot) {
    return 0x7fff00000000ull - (u64(slot) << 21);
}

constexpr u64 queue_base(unsigned slot) {
    return stack_top(slot) + page_size;
}

template <class T = u8> T *direct(u64 pa) {
    return reinterpret_cast<T *>(boot::direct_base + pa);
}

void initialize(const boot::Info &info);
u64 kernel_root();
u64 allocate();
void release(u64 pa);
usize free_count();
void synchronize(u64 root);

enum Permission : u64 { read = 0, write = 1, execute = 2 };

class Space {
    u64 table_{};
    u64 *walk(u64 va, bool create) const;
    void prune(u64 va);

  public:
    u64 root() const { return table_; }

    bool create();
    void destroy();
    bool map(u64 va, u64 pa, u64 permissions, bool owned = false);
    bool fresh(u64 va, usize pages, u64 permissions);
    void unmap(u64 va, usize pages);
    bool load(const elf::Image &image);
    u64 physical(u64 va, u64 permissions = read) const;
    bool copy_from(void *output, u64 address, usize length) const;
    bool copy_to(u64 address, const void *input, usize length) const;

    template <class T> bool fetch(u64 address, T &object) const {
        return copy_from(&object, address, sizeof(T));
    }

    template <class T> bool store(u64 address, const T &object) const {
        return copy_to(address, &object, sizeof(T));
    }
};
} // namespace kernel::vm
