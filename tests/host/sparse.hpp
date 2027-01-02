#pragma once
#include "services/files/backing.hpp"
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>
#include <sys/mman.h>

namespace services::fs {
// Keep holes inaccessible. A test accidentally touching a retired page
// fails immediately, even if there is enough host RAM to satisfy the read.
class Volume {
    static inline std::map<u8 *, Volume *> devices;
    friend struct Backing;

  public:
    Backing memory;
    std::set<u64> pages;
    int allowance{-1};
    bool fail_scan{};

    explicit Volume(usize count = 4096) {
        const auto bytes = count * page_size;
        auto *data = mmap(nullptr, bytes, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
        if (data == MAP_FAILED)
            throw std::runtime_error("reserve test volume");
        memory = {static_cast<u8 *>(data), bytes};
        devices.emplace(memory.base, this);
    }

    Volume(const Volume &other) : Volume(other.memory.bytes / page_size) {
        for (auto offset : other.pages) {
            if (memory.populate(offset) != Status::ok)
                throw std::runtime_error("copy test volume");
            memcpy(memory.base + offset, other.memory.base + offset, page_size);
        }
    }

    Volume &operator=(const Volume &) = delete;

    ~Volume() {
        devices.erase(memory.base);
        munmap(memory.base, memory.bytes);
    }

    template <class T> T &at(u64 offset) { return *reinterpret_cast<T *>(memory.base + offset); }

    u64 ref(const void *address) const { return static_cast<const u8 *>(address) - memory.base; }
};

} // namespace services::fs
