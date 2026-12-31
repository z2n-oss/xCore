#pragma once
#include "index/pages.hpp"
#include "index/slots.hpp"
#include "vm/metadata.hpp"
#include <xc/abi.hpp>
#include <xc/result.hpp>

namespace kernel {
using namespace xc;

namespace vm {
struct Region;
class RetiredRegions;
} // namespace vm

struct Device;
struct Port;
struct Process;

struct Capability {
    // A private top bit keeps a queued grant hidden even from a caller
    // that predicts its slot and generation.
    static constexpr u32 reserved = 1u << 31;
    static constexpr u32 last_generation = reserved - 1;
    u32 generation{};
    Object kind;
    Rights rights;
    u32 badge{};

    union {
        vm::Region *region;
        Device *device;
        Port *port;
    };

    static Capability reservation(vm::Region &object, Rights rights) {
        return {
            .generation = reserved, .kind = Object::region, .rights = rights, .region = &object};
    }

    void clear(Process &owner, u32 index, vm::RetiredRegions &retired);
};

// A policy counts addressable slots, including permanently exhausted
// generations. The default uses the whole name space as memory permits.
struct HandleLimits {
    u32 slots = ~u32{};
};

class HandleTable {
  public:
    // Each stripe gets eight cache lines in the initial metadata page.
    // The stripe count governs locking, independent of CPUs and quota.
    static constexpr unsigned count = page_size / 512;
    static constexpr unsigned width = 16;
    static constexpr unsigned per_segment = width * count;

    static constexpr u32 index(Handle handle) { return u32(handle.value) - 1; }

    static constexpr u32 generation(Handle handle) { return u32(handle.value >> 32); }

    static constexpr Handle encode(u32 index, u32 generation) {
        return Handle{(u64(generation) << 32) | (index + 1)};
    }

    static constexpr unsigned stripe(u32 slot) { return slot / width % count; }

  private:
    struct alignas(64) Group {
        Slots<width> vacant;
        Slots<width, false> ports;
        Group *next{};
        u32 base{};
        Capability entries[width]{};
    };

    struct Segment {
        Group groups[count];
    };

  public:
    struct alignas(64) Bank {
        TicketLock lock{contention::Group::handles};

      private:
        friend HandleTable;
        Group *first_{};

        void include(Group &group) {
            group.next = first_;
            __atomic_store_n(&first_, &group, __ATOMIC_RELAXED);
        }

      public:
        // An unlocked reader uses the pointer as a hint only.
        bool full_hint() const { return !__atomic_load_n(&first_, __ATOMIC_RELAXED); }

        // Called with the stripe locked. Every visited group contributes
        // at least one slot, so the submission bounds the walk.
        unsigned available(unsigned wanted) const {
            unsigned found = 0;
            for (auto *group = first_; group && found < wanted; group = group->next) {
                auto bits = group->vacant;
                while (found < wanted && bits.take() != width)
                    ++found;
            }
            return found;
        }
    };

  private:
    struct Root {
        Bank banks[count];
        Segment first;
    };

    static_assert(sizeof(Root) <= page_size && sizeof(Handle) == sizeof(u64));

    struct Metadata {
        static constexpr auto allocate = vm::metadata_frame;
        static constexpr auto release = vm::release_metadata;

        static u64 *data(u64 pa) { return vm::direct<u64>(pa); }

        struct Batch {
            void add(u64 pa) { vm::release_metadata(pa); }
        };
    };

    // Segment zero lives in the root. Each following radix tier covers
    // one more digit of the segment number. Appending a tier never moves
    // a published slot or changes another tier's addressing.
    static constexpr unsigned bits = __builtin_ctz(page_size / sizeof(u64));
    static constexpr unsigned tiers = (32 - __builtin_ctz(per_segment) + bits - 1) / bits;
    static_assert((per_segment & (per_segment - 1)) == 0);

    static unsigned tier(u32 number) { return (31 - __builtin_clz(number)) / bits; }

    static constexpr u64 capacity(unsigned level) { return 1ull << ((level + 1) * bits); }

    static void dispose(Root *root) {
        root->~Root();
        vm::release_metadata(reinterpret_cast<u64>(root) - boot::direct_base);
    }

    HandleLimits limits_;
    UniqueResource<Root *, dispose> root_;
    index::Pages<Metadata, 1, 0> tree_[tiers];
    u32 segments_{};

    Segment &segment(u32 number) const {
        if (!number)
            return root_->first;
        const auto level = tier(number);
        return *vm::direct<Segment>(tree_[level].lookup(number, capacity(level)));
    }

    Group &group(u32 slot) const { return segment(slot / per_segment).groups[stripe(slot)]; }

    [[nodiscard]] Status append();

  public:
    unsigned next{}; // Round-robin long-lived grants under exclusive ownership.

    HandleTable() = default;
    HandleTable(const HandleTable &) = delete;
    HandleTable &operator=(const HandleTable &) = delete;

    [[nodiscard]] Status prepare(HandleLimits limits = {});
    [[nodiscard]] Status inherit(const HandleTable &parent);
    void reset();

    u32 segments() const { return __atomic_load_n(&segments_, __ATOMIC_ACQUIRE); }

    bool valid(Handle handle) const {
        const auto version = generation(handle);
        const auto i = index(handle);
        return version && version <= Capability::last_generation && i < limits_.slots &&
               i / per_segment < segments();
    }

    Bank &bank(unsigned b) { return root_->banks[b]; }

    TicketLock &lock(Handle handle) { return bank(stripe(index(handle))).lock; }

    Capability &operator[](u32 i) { return group(i).entries[i % width]; }

    [[nodiscard]] Handle issue(unsigned b, Capability next);
    [[nodiscard]] Result<Handle> install(unsigned first, Capability next);
    void vacate(u32 index);

    Capability *lookup(Handle handle, Object type) {
        if (!valid(handle))
            return nullptr;
        auto &cap = (*this)[index(handle)];
        if (__atomic_load_n(&cap.generation, __ATOMIC_ACQUIRE) != generation(handle) ||
            cap.kind == Object::none)
            return nullptr;
        return type == Object::none || cap.kind == type ? &cap : nullptr;
    }

    // Delivery and withdrawal are mutually exclusive under the endpoint
    // claim or scheduling ownership. Only delivery can make the slot
    // visible to a sibling that holds just its bank guard.
    Capability &reservation(Handle handle) {
        if (!valid(handle))
            panic("invalid grant slot");
        auto &cap = (*this)[index(handle)];
        if (cap.generation != (Capability::reserved | generation(handle)) ||
            cap.kind != Object::region)
            panic("missing grant reservation");
        return cap;
    }

    void publish_grant(Handle handle) {
        auto &cap = reservation(handle);
        __atomic_store_n(&cap.generation, generation(handle), __ATOMIC_RELEASE);
    }

    // The writer alone can change port membership. A participant can
    // reject a changing memory slot before reading any capability fields.
    const Capability *port(Handle handle) {
        if (!valid(handle))
            return nullptr;
        const auto i = index(handle);
        const auto &part = group(i);
        if (!part.ports.contains(i % width))
            return nullptr;
        const auto &cap = part.entries[i % width];
        return cap.generation == generation(handle) ? &cap : nullptr;
    }

    template <class F> void allocated(F fn) const {
        for (u32 n = 0; n < segments_; ++n)
            for (const auto &part : segment(n).groups)
                part.vacant.allocated([&](unsigned i) {
                    if (part.entries[i].kind != Object::none)
                        fn(part.base + i);
                });
    }
};

u64 count_handles();
} // namespace kernel
