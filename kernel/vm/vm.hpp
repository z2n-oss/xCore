#pragma once
#include "pool.hpp"
#include "tables.hpp"
#include "index/packed.hpp"
#include "index/shared.hpp"
#include "index/word_domain.hpp"
#include <xc/result.hpp>

namespace kernel::vm {
void initialize_cpus(unsigned count);

// An explicitly shared object owns its resident frames. Its lifetime is the
// union of its open capabilities and its mappings, including split ranges.
class RegionRef;

struct Region {
    index::SharedPages<DataFrames> pages;
    u64 length;
    usize refs;
    WordDirectory waits;
    bool exclusive{};

  private:
    friend class RetiredRegions;
    Region *next_{};
    bool mapped_{};

    bool release_ref();

  public:
    static void initialize(unsigned count);
    [[nodiscard]] static RegionRef create(u64 bytes);
    static usize count();
    void retain(usize count = 1);
    void drop();
    u64 frame(u64 offset, bool allow_allocation);

    bool attach() { return !__atomic_exchange_n(&mapped_, true, __ATOMIC_ACQUIRE); }

    void detach() { __atomic_store_n(&mapped_, false, __ATOMIC_RELEASE); }
};

// Only unreachable objects can be linked here. An ordered cancellation
// can retire many grants before it releases scheduler ownership.
class [[nodiscard]] RetiredRegions {
    Region *first_{};

  public:
    RetiredRegions() = default;
    RetiredRegions(const RetiredRegions &) = delete;
    RetiredRegions &operator=(const RetiredRegions &) = delete;

    ~RetiredRegions() { drain(); }

    explicit operator bool() const { return first_ != nullptr; }

    void drop(Region &region);
    void drain();
};

// Copying an area during a split or fork takes a new object reference.
// The final area can outlive the handle that originally created it.
class [[nodiscard]] RegionRef {
    Region *region_{};

  public:
    RegionRef() = default;

    explicit RegionRef(Region *region) : region_(region) {
        if (region_)
            region_->retain();
    }

    // Transfer an existing reference across a capability boundary.
    static RegionRef adopt(Region *owned) {
        RegionRef ref;
        ref.region_ = owned;
        return ref;
    }

    [[nodiscard]] Region *release() {
        auto *owned = region_;
        region_ = nullptr;
        return owned;
    }

    RegionRef(const RegionRef &other) : RegionRef(other.region_) {}

    RegionRef(RegionRef &&other) noexcept : region_(other.region_) { other.region_ = nullptr; }

    RegionRef &operator=(RegionRef other) noexcept {
        auto *previous = region_;
        region_ = other.region_;
        other.region_ = previous;
        return *this;
    }

    ~RegionRef() {
        if (region_)
            region_->drop();
    }

    explicit operator bool() const { return region_ != nullptr; }

    bool operator==(const RegionRef &) const = default;

    Region *get() const { return region_; }

    Region *operator->() const { return region_; }

    Region &operator*() const { return *region_; }
};

constexpr bool valid_alignment(u64 alignment, u64 phase = 0) {
    return alignment >= page_size && alignment <= user_end && !(alignment & (alignment - 1)) &&
           phase < alignment && phase % page_size == 0;
}

enum class Use : u8 {
    anonymous,
    shared,
    image,
    borrowed,
    immutable,
    startup,
    thread,
    guard,
    ring,
    storage
};

struct Area;
using AreaIndex = index::Packed<Area, 127>;

struct Area {
    u64 begin, end;
    Access access, maximum;
    Use use;
    // Only a split may remove an allocation boundary. A neighbor owned
    // by another RAII mapping must remain independently releasable.
    bool joins_previous{};
    RegionRef object{};
    u64 offset{};
    // Lazy initialization borrows only permanently immutable source bytes.
    // bytes may start or finish in the middle of the first or last page.
    Bytes bytes{};
    u64 data_address{};
    Area *previous{}, *next{};
    AreaIndex::Hook hook{};

    bool borrowed() const { return use == Use::borrowed || use == Use::immutable; }

    bool managed() const {
        return use == Use::anonymous || use == Use::shared || use == Use::image;
    }
};

// Detached areas pin shared regions through invalidation and wait
// cancellation. Use the detached list nodes to
// avoid allocating a second list while under memory pressure.
class [[nodiscard]] RetiredAreas {
    Area *head_{};

  public:
    RetiredAreas() = default;
    RetiredAreas(const RetiredAreas &) = delete;
    RetiredAreas &operator=(const RetiredAreas &) = delete;
    ~RetiredAreas();

    const Area *first() const { return head_; }

    void add(Area *first, Area *last) {
        last->next = head_;
        head_ = first;
    }
};

using Areas = Pool<Area, PoolMode::private_space>;

class Space {
    PageTable pages_;
    Areas::LocalPool areas_;
    AreaIndex ranges_{};
    Area *recent_{};
    bool system_{};

    Status change(u64 base, u64 length, Access access, bool erase, bool internal, bool seal,
                  RetiredAreas *removed = nullptr);
    Area *split(Area &left, Areas::Item right, u64 position);
    void coalesce(Area *first, u64 end);
    u64 populate(const Area &area, u64 page);

  public:
    Space() = default;
    Space(const Space &) = delete ("clone mappings explicitly with clone_into");
    Space &operator=(const Space &) = delete ("an address space owns its page tree");

    ~Space() { destroy(); }

    u64 root() const { return pages_.root(); }

    Residency &residents() { return pages_.residents; }

    bool create(bool system);
    void destroy();

    bool can_allocate() const { return system_ || !under_pressure(); }

    const Area *lookup(u64 va);
    u64 find(u64 length, u64 alignment = page_size, u64 phase = 0, u64 minimum = user_min) const;
    Status insert(Area area);
    [[nodiscard]] Result<u64> expose(boot::Range range, Use use = Use::borrowed);
    [[nodiscard]] boot::Range immutable(u64 address, u64 bytes);
    [[nodiscard]] Result<u64> map(const abi::MapRequest &request, RegionRef object, Access maximum);
    [[nodiscard]] Result<u64> storage_page(u64 address, abi::PageOp operation);

    Status unmap(u64 base, u64 length, bool internal = false, RetiredAreas *removed = nullptr) {
        return change(base, length, Access::none, true, internal, false, removed);
    }

    Status protect(u64 base, u64 length, Access access, bool seal = false) {
        return change(base, length, access, false, false, seal);
    }

    bool clone_into(Space &child);
    [[nodiscard]] Result<u64> snapshot_into(Space &target, u64 base, u64 length, u64 dest,
                                            Access access);

    [[nodiscard]] Result<u64> snapshot(u64 base, u64 length) {
        return snapshot_into(*this, base, length, 0, Access::none);
    }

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

// Contiguous additions are transactional. A partially populated stack,
// ring pair or snapshot owns everything up to cursor() until commit.
class [[nodiscard]] Reservation {
    Space &space_;
    u64 begin_, cursor_;

  public:
    Reservation(Space &space, u64 begin) : space_(space), begin_(begin), cursor_(begin) {}

    Reservation(const Reservation &) = delete;
    Reservation &operator=(const Reservation &) = delete;
    ~Reservation();

    [[nodiscard]] bool append(u64 size, Access access, Use use) {
        return append(size, access, access, use);
    }

    [[nodiscard]] bool append(u64 size, Access access, Access maximum, Use use) {
        if (space_.insert({cursor_, cursor_ + size, access, maximum, use}) != Status::ok)
            return false;
        cursor_ += size;
        return true;
    }

    u64 cursor() const { return cursor_; }

    void commit() noexcept { begin_ = cursor_; }
};
} // namespace kernel::vm
