#pragma once
#include "diag/counter.hpp"
#include "diag/trace.hpp"
#include "index/deadlines.hpp"
#include "index/local.hpp"
#include "word_cache.hpp"
#include "task/thread.hpp"

namespace kernel::sched {
// Each CPU owns its registers, FIFO and counters. Senders
// publish slots through two independent sets of coalesced notifications.
// An assignment pins the process until the receiving CPU gives it up.
struct alignas(64) Cpu {
    Thread *current{};
    vm::Residency *active{};
    LocalCount switches{}, ticks{}, preemptions{};
    LocalCount local_wakes{}, remote_wakes{}, polls{}, hits{}, root_reuses{};
    LocalCount word_cached{}, word_resolved{}, word_ordered{}, word_early{};
    u32 notifications{};

  private:
    unsigned index_{};
    index::Pressure<max_threads> pressure_;
    static Cpu owners_[arch::max_cpus];
    constexpr Cpu() = default;

  public:
    Cpu(const Cpu &) = delete;
    Cpu &operator=(const Cpu &) = delete;

    static void initialize();

    static Cpu &local() { return owners_[arch::cpu()]; }

    unsigned id() const { return index_; }

    static unsigned active_count();
    static void sample(abi::Statistics &out);

    static unsigned load_hint(unsigned cpu) {
        const auto &owner = owners_[cpu];
        return owner.pressure_.hint(owner.posted);
    }

    void arrive(unsigned count = 1) {
        if (!pressure_.arrive(count))
            panic("too many CPU assignments");
    }

    void depart() {
        if (!pressure_.depart())
            panic("missing CPU assignment");
    }

    // A remote sender may publish an assignment or request a recheck.
    // It has no access to the receiving CPU's FIFO or live registers.
    static void post(unsigned target, unsigned slot) {
        if (!owners_[target].posted.post(slot))
            panic("duplicate remote assignment");
    }

    static void reconsider(unsigned target, unsigned slot) {
        if (owners_[target].changes.post(slot)) {
            auto &sender = local();
            if (target != sender.id())
                sender.notifications |= 1u << target;
        }
    }

    u32 collect_wakes() {
        const auto set = notifications;
        notifications = 0;
        return set;
    }

    index::LocalQueue<max_threads> ready;
    index::DeadlineQueue timers;

    static void cancel_timer(unsigned owner, index::Deadline &timer) {
        owners_[owner].timers.erase(timer);
    }

    index::Signals<max_threads> posted, changes;
    WordCache word_cache;

    void enqueue(unsigned slot) {
        if (!ready.push(slot))
            panic("duplicate runnable slot");
    }

    void admit() {
        const auto before = ready.count();
        posted.drain([&](unsigned slot) { enqueue(slot); });
        if (const auto accepted = ready.count() - before)
            arrive(accepted);
    }

    Thread *take() {
        trace::record(trace::Op::schedule, 0, index_, ready.count(), ready.count(),
                      arch::cpu_count());
        const auto slot = ready.take();
        return slot == max_threads ? nullptr : &threads[slot];
    }

    // A blocking call has committed. A writer for a different process
    // can still have posted a change for an older entry in this FIFO.
    // The owner must handle it after leaving admission, with no live
    // caller. The ready entries retain their existing pressure credits.
    [[nodiscard]] Thread *dispatch_after_wait() {
        if (changes.pending()) {
            current = nullptr;
            return nullptr;
        }
        current = &take_ready();
        switches.add();
        return current;
    }

    Thread &take_ready() {
        auto *thread = take();
        if (!thread)
            panic("missing local handoff");
        return *thread;
    }
};

} // namespace kernel::sched
