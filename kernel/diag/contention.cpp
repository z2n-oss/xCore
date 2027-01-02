#include "contention.hpp"
#ifdef XCORE_LOCK_PROFILE
#include "arch/x86_64/platform.hpp"
#include "arch/per_cpu.hpp"
#include "diag/print.hpp"

namespace kernel::contention {
namespace {
// Entry is non-preemptible. Only this CPU writes its counters, and
// shutdown reads the fields independently without taking another lock.
struct alignas(64) Local {
    Metric metrics[groups]{};
    unsigned held[groups]{};
};

constinit arch::PerCpu<Local> cpus;
bool enabled;
unsigned active_snapshots, snapshot_peak;

u64 read(const u64 &field) {
    return __atomic_load_n(&field, __ATOMIC_ACQUIRE);
}

void add(u64 &field, u64 value = 1) {
    __atomic_store_n(&field, read(field) + value, __ATOMIC_RELEASE);
}

void maximum(u64 &field, u64 value) {
    if (value > read(field))
        __atomic_store_n(&field, value, __ATOMIC_RELEASE);
}
} // namespace

void begin() {
    cpus.initialize(arch::cpu_count());
    enabled = true;
}

SnapshotProbe::SnapshotProbe(bool snapshot) : snapshot_(snapshot) {
    if (snapshot_) {
        const auto active = __atomic_add_fetch(&active_snapshots, 1, __ATOMIC_RELAXED);
        __atomic_fetch_max(&snapshot_peak, active, __ATOMIC_RELAXED);
    }
}

SnapshotProbe::~SnapshotProbe() {
    if (snapshot_)
        __atomic_fetch_sub(&active_snapshots, 1, __ATOMIC_RELAXED);
}

u64 Probe::timestamp() {
    u32 low, high;
    asm volatile("lfence; rdtsc; lfence" : "=a"(low), "=d"(high)::"memory");
    return (u64(high) << 32) | low;
}

void Probe::acquired(u64 queued_at) {
    if (!enabled)
        return;
    start_ = timestamp();
    auto &cpu = cpus[arch::cpu()];
    const auto group = unsigned(group_);
    auto &counter = cpu.metrics[group];
    add(counter.taken);
    if (queued_at) {
        add(counter.queued);
        add(counter.wait_tsc, start_ - queued_at);
        maximum(counter.longest_wait, start_ - queued_at);
    }
    for (unsigned i = 0; i < groups; ++i)
        if (cpu.held[i])
            add(counter.under[i]);
    ++cpu.held[group];
}

void Probe::missed() const {
    if (enabled)
        add(cpus[arch::cpu()].metrics[unsigned(group_)].missed);
}

void Probe::released() {
    if (!enabled)
        return;
    const auto elapsed = timestamp() - start_;
    auto &cpu = cpus[arch::cpu()];
    const auto group = unsigned(group_);
    if (!cpu.held[group]--)
        panic("unbalanced lock profile");
    auto &counter = cpu.metrics[group];
    add(counter.held_tsc, elapsed);
    maximum(counter.longest_hold, elapsed);
}

void dump() {
    // Peers keep running. Read monotone counters in reverse publication order.
    // Observing a maximum includes its duration in the later total. Observing
    // a duration or nested acquisition includes the corresponding acquisition.
    Report report{.cpu_count = cpus.size()};
    for (const auto &cpu : cpus)
        for (unsigned i = 0; i < groups; ++i) {
            const auto &src = cpu.metrics[i];
            auto &out = report.metrics[i];
            out.longest_hold = max(out.longest_hold, read(src.longest_hold));
            out.held_tsc += read(src.held_tsc);
            for (unsigned j = 0; j < groups; ++j)
                out.under[j] += read(src.under[j]);
            out.longest_wait = max(out.longest_wait, read(src.longest_wait));
            out.wait_tsc += read(src.wait_tsc);
            out.queued += read(src.queued);
            out.taken += read(src.taken);
            out.missed += read(src.missed);
        }
    // This is part of the lock-profile report at every log level.
    debugcon(xc::format("xCore: snapshot peak={:#x}\n",
                        __atomic_load_n(&snapshot_peak, __ATOMIC_RELAXED)));
    emit(&report, sizeof(report));
}
} // namespace kernel::contention
#endif
