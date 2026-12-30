#pragma once
#include "tables.hpp"
#include "index/packed.hpp"
#include "index/binary.hpp"
#include <xc/result.hpp>

namespace kernel::vm {
// An explicitly shared object owns its resident frames. Its lifetime is the
// union of its open capabilities and its mappings, including split ranges.
struct Region {
    struct Chunk;
    Chunk *chunks;
    u64 length;
    usize refs;

    static Region *create(u64 bytes);
    static usize count();
    void retain();
    void drop();
    u64 frame(u64 offset, bool allow_allocation);
};

enum class Use : u8 { anonymous, shared, image, archive, startup, stack, guard, ring };

struct Area;
using AreaIndex = index::Packed<index::RedBlack, 127>::Table<Area>;

struct Area {
    u64 begin, end;
    Access access, maximum;
    Use use;
    Region *object{};
    u64 offset{};
    // Image initialization bytes are immutable slices of the boot archive.
    // bytes may start or finish in the middle of the first or last page.
    Bytes bytes{};
    u64 data_address{};
    Area *previous{}, *next{};
    AreaIndex::Hook hook{};

    bool managed() const {
        return use == Use::anonymous || use == Use::shared || use == Use::image;
    }
};

class Space {
    PageTable pages_;
    AreaIndex ranges_{};
    Area *recent_{};
    bool system_{};

    Status change(u64 base, u64 length, Access access, bool erase, bool internal, bool seal);
    void split(Area &left, Area *right, u64 position);
    void coalesce(Area *first, u64 end);
    u64 populate(const Area &area, u64 page);

  public:
    u64 root() const { return pages_.root(); }

    bool create(bool system);
    void destroy();

    bool can_allocate() const { return system_ || !under_pressure(); }

    const Area *lookup(u64 va);
    u64 find(u64 length, u64 alignment = page_size, u64 phase = 0, u64 minimum = user_min) const;
    Status insert(Area area);
    [[nodiscard]] Result<u64> map(const abi::MapRequest &request, Region *object, Access maximum);

    Status unmap(u64 base, u64 length, bool internal = false) {
        return change(base, length, Access::none, true, internal, false);
    }

    Status protect(u64 base, u64 length, Access access, bool seal = false) {
        return change(base, length, access, false, false, seal);
    }

    bool clone_into(Space &child);
    [[nodiscard]] Result<u64> snapshot(u64 base, u64 length);

    u64 physical(u64 va, Access needed = Access::read);
    bool fault(u64 va, u64 error);
    bool copy_from(void *output, u64 address, usize length);
    bool copy_to(u64 address, const void *input, usize length);

    template <class T> bool fetch(u64 address, T &object) {
        return copy_from(&object, address, sizeof(T));
    }

    template <class T> bool store(u64 address, const T &object) {
        return copy_to(address, &object, sizeof(T));
    }
};
} // namespace kernel::vm
