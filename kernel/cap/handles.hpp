#pragma once
#include "arch/x86_64/platform.hpp"
#include "index/slots.hpp"
#include "sync.hpp"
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

inline constexpr unsigned max_handles = 48;

struct Capability {
    // A user handle carries at most 24 generation bits. Reserve one
    // unreachable bit so even a predicted handle fails ordinary lookup.
    static constexpr u32 reserved = 1u << 31;
    static constexpr u32 last_generation = 0x7fffff;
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

// A slot keeps its identity across CPU migration, fork and reuse. Only
// allocation prefers the calling CPU. All banks share one process quota.
struct HandleTable {
    static constexpr unsigned count = arch::max_cpus;
    static_assert(max_handles % count == 0 && max_handles < 256);
    static constexpr unsigned width = max_handles / count;

    struct alignas(64) Bank {
        TicketLock lock{contention::Group::handles};

      private:
        Slots<width> vacant_;
        bool full_{};

      public:
        Capability entries[width]{};

        // A stale hint can only send an allocator to the next bank.
        // The ordered path checks actual availability before failing.
        bool full_hint() const { return __atomic_load_n(&full_, __ATOMIC_RELAXED); }

        const Slots<width> &vacant() const { return vacant_; }

        unsigned take() {
            const auto offset = vacant_.take();
            if (vacant_.first() == width)
                __atomic_store_n(&full_, true, __ATOMIC_RELAXED);
            return offset;
        }

        void give(unsigned offset) {
            vacant_.give(offset);
            __atomic_store_n(&full_, false, __ATOMIC_RELAXED);
        }

        // Exclusive snapshot of the parent into an unpublished child.
        // Copy exhausted generations as well as live capabilities.
        void inherit(const Bank &from) {
            vacant_ = from.vacant_;
            full_ = from.full_;
            for (unsigned i = 0; i < width; ++i)
                entries[i] = from.entries[i];
        }
    };

    Bank banks[count];
    unsigned next{}; // Spread long-lived grants under exclusive ownership.
    // Only an exclusive operation can add, remove or rebind a port.
    // This filter lets a participant reject a changing memory slot
    // without touching its bank. Generation and rights checks still apply.
    Slots<max_handles, false> ports;

    static constexpr unsigned index(Handle handle) { return (handle.value & 255) - 1; }

    TicketLock &lock(Handle handle) {
        const auto i = index(handle);
        return banks[i < max_handles ? i / width : 0].lock;
    }

    Capability &operator[](unsigned i) { return banks[i / width].entries[i % width]; }

    Capability *lookup(Handle handle, Object type) {
        const auto i = index(handle);
        if (i >= max_handles)
            return nullptr;
        auto &cap = (*this)[i];
        if (__atomic_load_n(&cap.generation, __ATOMIC_ACQUIRE) != handle.value >> 8 ||
            cap.kind == Object::none)
            return nullptr;
        return type == Object::none || cap.kind == type ? &cap : nullptr;
    }

    // Delivery and withdrawal are mutually exclusive under the endpoint
    // claim or scheduling ownership. Only delivery can make the slot
    // visible to a sibling that holds just its bank guard.
    Capability &reservation(Handle handle) {
        const auto i = index(handle);
        if (i >= max_handles)
            panic("invalid grant slot");
        auto &cap = (*this)[i];
        if (cap.generation != (Capability::reserved | (handle.value >> 8)) ||
            cap.kind != Object::region)
            panic("missing grant reservation");
        return cap;
    }

    void publish_grant(Handle handle) {
        auto &cap = reservation(handle);
        __atomic_store_n(&cap.generation, handle.value >> 8, __ATOMIC_RELEASE);
    }

    // A port cannot change under admission. Other slots can change
    // independently, so filter the supplied index before reading a slot.
    const Capability *port(Handle handle) {
        return ports.contains(index(handle)) ? lookup(handle, Object::port) : nullptr;
    }

    template <class F> void allocated(F fn) const {
        for (unsigned b = 0; b < count; ++b)
            banks[b].vacant().allocated([&](unsigned i) { fn(b * width + i); });
    }
};

u64 count_handles();
} // namespace kernel
