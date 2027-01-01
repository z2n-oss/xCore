#pragma once
#include "diag/counter.hpp"
#include "arch/per_cpu.hpp"
#include "diag/trace.hpp"
#include "index/deadlines.hpp"
#include "index/local.hpp"
#include "word_cache.hpp"
#include "wakes.hpp"
#include "index/parking.hpp"
#include "task/thread.hpp"

namespace kernel::sched {
// Each CPU owns its registers, FIFO and counters. A remote
// post transfers a unique assignment. The process owner can separately
// request a control check. The receiving CPU pins both thread and process
// until it withdraws any change and gives up the assignment.
struct alignas(64) Cpu {
    Thread *current{};
    // Private to this CPU. Peers use the address space's residency set.
    vm::Residency *active{};
    LocalCount switches{}, ticks{}, preemptions{}, forks{};
    LocalBalance processes, threads;
    // Local APIC programming belongs only to this CPU. A remote
    // cancellation may leave an early interrupt, never a late alarm.
    u64 alarm{forever}, quantum{forever};
    u32 retry_irqs{};
    bool retry_events{};
    LocalCount local_wakes{}, remote_wakes{}, polls{}, hits{}, root_reuses{};
    LocalCount word_cached{}, word_resolved{}, word_ordered{}, word_early{};

  private:
    CpuId index_{};
    WakeTargets wakes_;
    index::Pressure pressure_;
    friend class arch::PerCpu<Cpu>;
    static arch::PerCpu<Cpu> owners_;
    constexpr Cpu() = default;

  public:
    Cpu(const Cpu &) = delete;
    Cpu &operator=(const Cpu &) = delete;

    static void initialize() {
        owners_.initialize(arch::cpu_count());
        for (unsigned cpu = 0; cpu < owners_.size(); ++cpu)
            owners_[cpu].index_ = cpu;
        WakeTargets::initialize(owners_.size(),
                                [](unsigned i) -> WakeTargets & { return owners_[i].wakes_; });
    }

    static Cpu &local() { return owners_[arch::cpu()]; }

    CpuId id() const { return index_; }

    static void sample(abi::Statistics &out);

    [[nodiscard]] static Result<abi::CpuStatistics> sample_one(u64 index) {
        if (index >= arch::cpu_count())
            return std::unexpected(Status::invalid);
        const auto &cpu = owners_[index];
        return abi::CpuStatistics{cpu.switches.read(), cpu.ticks.read()};
    }

    static u64 load_hint(unsigned cpu) {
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
    static void post(unsigned target, Thread &thread) {
        if (!owners_[target].posted.post(thread))
            panic("duplicate remote assignment");
    }

    static void reconsider(unsigned target, Thread &thread) {
        if (owners_[target].changes.post(thread)) {
            auto &sender = local();
            if (target != sender.id())
                sender.wakes_.add(target);
        }
    }

    index::Parking parking;

    static bool parked(unsigned cpu) { return owners_[cpu].parking.parked(); }

    void wake_parked(unsigned target) {
        if (owners_[target].parking.claim())
            wakes_.add(target);
    }

    void flush_wakes() {
        wakes_.flush(
            [](u64 mask, unsigned base) { arch::notify_peers(mask, arch::wake_vector, base); });
    }

    index::LocalQueue<Thread> ready;
    index::DeadlineQueue timers;

    static void cancel_timer(unsigned owner, index::Deadline &timer) {
        owners_[owner].timers.erase(timer);
    }

    index::Inbox<Thread> posted;
    index::Changes<Thread, &Thread::change_links> changes;
    WordCache word_cache;

    void enqueue(Thread &thread) {
        if (!ready.push(thread))
            panic("duplicate runnable thread");
    }

    void admit() {
        if (const auto accepted = posted.drain(ready))
            arrive(accepted);
    }

    Thread *take() {
        trace::record(trace::Op::schedule, 0, index_, ready.count(), ready.count(),
                      arch::cpu_count());
        return ready.take();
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
