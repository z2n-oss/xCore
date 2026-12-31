#pragma once
#include "word_waits.hpp"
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
  public:
    static constexpr unsigned no_timer = ~0u;

    struct alignas(u64) Snapshot {
        unsigned owner{no_timer};
        u16 bucket{};
        Phase reason{};

        bool armed_on(unsigned cpu) const { return owner == cpu; }

        Status expiration() const { return reason == Phase::sleep ? Status::ok : Status::timeout; }
    };

  private:
    static_assert(WordWaits::hash_bits <= 16);
    static_assert(__atomic_always_lock_free(sizeof(Snapshot), nullptr));
    Snapshot state_{};

  public:
    Snapshot read() const {
        Snapshot value;
        __atomic_load(&state_, &value, __ATOMIC_ACQUIRE);
        return value;
    }

    void publish(Phase reason, unsigned cpu = no_timer, unsigned bucket = 0) {
        Snapshot next{cpu, u16(bucket), reason};
        __atomic_store(&state_, &next, __ATOMIC_RELEASE);
    }

    operator Phase() const { return read().reason; }

    WaitState &operator=(Phase reason) {
        publish(reason);
        return *this;
    }
};

static_assert(sizeof(WaitState) == sizeof(u64));
} // namespace kernel
