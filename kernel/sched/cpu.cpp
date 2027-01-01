#include "cpu.hpp"
#include "clock.hpp"
#include "diag/stats.hpp"
#include "scheduler.hpp"

namespace kernel {
using sched::Cpu;
constinit arch::PerCpu<Cpu> Cpu::owners_;

void configure_scheduler(abi::Clock &clock) {
    clock.cpus = arch::cpu_count();
    clock.scale = arch::counter_scale();
    clock.uncertainty_ns = clock.scale ? 0 : arch::period_ms * monotonic::ms;
    clock.origin = monotonic::counter();
    sched::clock_page = &clock;
    Cpu::initialize();
}

void Cpu::sample(abi::Statistics &out) {
    out.cpus = arch::cpu_count();
    out.uptime_ms = now();
    out.processes = LocalBalance::sample(owners_, &Cpu::processes);
    out.threads = LocalBalance::sample(owners_, &Cpu::threads);
    for (unsigned i = 0; i < out.cpus; ++i) {
        auto &cpu = owners_[i];
        out.forks += cpu.forks.read();
        out.context_switches += cpu.switches.read();
        out.preemptions += cpu.preemptions.read();
        out.ipc_local += cpu.local_wakes.read();
        out.ipc_remote += cpu.remote_wakes.read();
        out.idle_hits += cpu.hits.read();
        out.idle_polls += cpu.polls.read();
        out.root_reuses += cpu.root_reuses.read();
        out.word_cached += cpu.word_cached.read();
        out.word_resolved += cpu.word_resolved.read();
        out.word_ordered += cpu.word_ordered.read();
        out.word_early += cpu.word_early.read();
        const auto &events = vm::counters.per_cpu[i];
        out.tlb_drains += events.drains.read();
        out.tlb_drain_targets += events.drain_targets.read();
        out.demand_faults += events.demand_faults.read();
        out.cow_copies += events.cow_copies.read();
        out.tlb_batches += events.batches.read();
        out.tlb_targets += events.targets.read();
        out.tlb_acknowledged += events.acknowledged.read();
        out.tlb_departures += events.departures.read();
        out.tlb_ipis += events.ipis.read();
        out.tlb_full += events.full.read();
    }
}

void read_cpu_stats(abi::Statistics &out) {
    Cpu::sample(out);
}
} // namespace kernel
