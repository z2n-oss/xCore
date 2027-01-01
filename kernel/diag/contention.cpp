#include "contention.hpp"
#ifdef XCORE_LOCK_PROFILE
#include "arch/x86_64/platform.hpp"
#include "arch/per_cpu.hpp"
#include "log.hpp"

namespace kernel::contention {
namespace {
// Entry is non-preemptible. Only this CPU writes its counters, and
// shutdown reads the fields independently without taking another lock.
struct alignas(64) Local {
    Metric metrics[groups]{};
    unsigned held[groups]{};
    Drain drain{};
};

constinit arch::PerCpu<Local> cpus;
constinit arch::PerCpu<Drain> rows;
bool enabled;
unsigned active_snapshots, snapshot_peak;

u64 read(const u64 &field) {
    return __atomic_load_n(&field, __ATOMIC_RELAXED);
}

void add(u64 &field, u64 value = 1) {
    __atomic_store_n(&field, read(field) + value, __ATOMIC_RELAXED);
}

void maximum(u64 &field, u64 value) {
    if (value > read(field))
        __atomic_store_n(&field, value, __ATOMIC_RELAXED);
}
} // namespace

void begin() {
    cpus.initialize(arch::cpu_count());
    rows.initialize(arch::cpu_count());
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

void closed(u64 elapsed, unsigned observed, bool extending) {
    if (!enabled)
        return;
    auto &row = cpus[arch::cpu()].drain;
    add(row.closures);
    if (extending)
        add(row.extensions);
    if (observed) {
        add(row.contended);
        add(row.observed, observed);
    }
    add(row.close_tsc, elapsed);
    maximum(row.max_close_tsc, elapsed);
}

void admission_busy() {
    if (enabled)
        add(cpus[arch::cpu()].drain.admission_busy);
}

void dump() {
    // Snapshot both reports before debug output extends the shutdown
    // critical section. Peers may still record admission failures.
    const DrainHeader header{.cpu_count = arch::cpu_count()};
    for (unsigned i = 0; i < header.cpu_count; ++i) {
        const auto &d = cpus[i].drain;
        rows[i] = {read(d.closures),  read(d.contended),     read(d.observed),
                   read(d.close_tsc), read(d.max_close_tsc), read(d.admission_busy),
                   read(d.extensions)};
    }
    Report report;
    for (const auto &cpu : cpus)
        for (unsigned i = 0; i < groups; ++i) {
            const auto &src = cpu.metrics[i];
            auto &out = report.metrics[i];
            out.taken += read(src.taken);
            out.queued += read(src.queued);
            out.missed += read(src.missed);
            out.wait_tsc += read(src.wait_tsc);
            out.held_tsc += read(src.held_tsc);
            out.longest_wait = max(out.longest_wait, read(src.longest_wait));
            out.longest_hold = max(out.longest_hold, read(src.longest_hold));
            for (unsigned j = 0; j < groups; ++j)
                out.under[j] += read(src.under[j]);
        }
    log("xCore: snapshot peak=");
    hex(__atomic_load_n(&snapshot_peak, __ATOMIC_RELAXED));
    log("\n");
    emit(&header, sizeof(header));
    emit(rows.begin(), header.cpu_count * sizeof(Drain));
    emit(&report, sizeof(report));
}
} // namespace kernel::contention
#endif
