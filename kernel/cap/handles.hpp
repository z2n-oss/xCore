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
        if (cap.kind == Object::none || cap.generation != handle.value >> 8)
            return nullptr;
        return type == Object::none || cap.kind == type ? &cap : nullptr;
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

// Hold the destination banks through CQ or mailbox publication. The
// preflight has no side effects on error. On success each populated
// position owns one distinct handle, even for repeated source objects.
class [[nodiscard]] GrantBatch {
    Guard destination_[HandleTable::count];
    Handle grants_[abi::depth]{};

  public:
    [[nodiscard]] Result<u32> transfer(Process &sender, Process &server,
                                       const abi::Submission *items, u32 count);

    Handle operator[](unsigned i) const { return grants_[i]; }
};
} // namespace kernel
