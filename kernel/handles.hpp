#pragma once
#include "arch/x86_64/platform.hpp"
#include "slots.hpp"
#include "sync.hpp"
#include <xc/abi.hpp>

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
    u32 generation{};
    Object kind;
    Rights rights;
    u32 badge{};

    union {
        vm::Region *region;
        Device *device;
        Port *port;
    };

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

    static constexpr unsigned index(Handle handle) { return (handle.value & 255) - 1; }

    TicketLock &lock(Handle handle) {
        const auto i = index(handle);
        return banks[i < max_handles ? i / width : 0].lock;
    }

    Capability &operator[](unsigned i) { return banks[i / width].entries[i % width]; }

    template <class F> void allocated(F fn) const {
        for (unsigned b = 0; b < count; ++b)
            banks[b].vacant().allocated([&](unsigned i) { fn(b * width + i); });
    }
};

} // namespace kernel
