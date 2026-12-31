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
    struct alignas(u32) Snapshot {
        CpuId owner{};
        u16 bucket : 11 {};
        bool armed : 1 {};
        Phase reason : 4 {};

        bool armed_on(unsigned cpu) const { return armed && owner == cpu; }

        Status expiration() const { return reason == Phase::sleep ? Status::ok : Status::timeout; }
    };

  private:
    static_assert(WordWaits::hash_bits <= 11 && u8(Phase::retiring) < 16);
    static_assert(__atomic_always_lock_free(sizeof(Snapshot), nullptr));
    Snapshot state_{};

  public:
    Snapshot read() const {
        Snapshot value;
        __atomic_load(&state_, &value, __ATOMIC_ACQUIRE);
        return value;
    }

    void publish(Snapshot next) { __atomic_store(&state_, &next, __ATOMIC_RELEASE); }

    operator Phase() const { return read().reason; }

    WaitState &operator=(Phase reason) {
        publish({.reason = reason});
        return *this;
    }
};

static_assert(sizeof(WaitState) == sizeof(u32));
} // namespace kernel
