#pragma once
#include "arch/x86_64/platform.hpp"
#include "index/list.hpp"
#include <xc/abi.hpp>

namespace kernel {
using namespace xc;

struct Thread;
using Waiters = index::List<Thread>;

// Scheduled threads are either executing or waiting on exactly one CPU.
// Only that CPU moves a thread between its local queue and the registers.
enum class Phase : u8 { unused, scheduled, event, word, sleep, join, child, exited, retiring };

// Sleep belongs to a single CPU. A reply may arrive while that CPU
// enters or leaves sleep. Publish the reason and timer owner in one word
// so a stale deadline cannot observe parts of different waits.
class WaitState {
    u32 state_{arch::max_cpus << 8};

  public:
    struct Snapshot {
        Phase reason;
        unsigned owner, bucket;

        bool armed_on(unsigned cpu) const { return owner == cpu; }

        Status expiration() const { return reason == Phase::sleep ? Status::ok : Status::timeout; }
    };

    Snapshot read() const {
        const u32 value = __atomic_load_n(&state_, __ATOMIC_ACQUIRE);
        return {Phase(value & 255), (value >> 8) & 255, value >> 16};
    }

    void publish(Phase reason, unsigned cpu = arch::max_cpus, unsigned bucket = 0) {
        __atomic_store_n(&state_, (bucket << 16) | (cpu << 8) | u32(reason), __ATOMIC_RELEASE);
    }

    operator Phase() const { return read().reason; }

    WaitState &operator=(Phase reason) {
        publish(reason);
        return *this;
    }
};

static_assert(sizeof(WaitState) == sizeof(u32));
} // namespace kernel
