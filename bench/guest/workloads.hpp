#pragma once
#include "../../tests/qemu/contention.hpp"
#include "../../tests/qemu/holdout.hpp"
#include "../../tests/qemu/interference.hpp"
#include "../../tests/qemu/threadlife.hpp"
#include <algorithm>
#include <array>

namespace checks {
struct Scenario {
    std::string_view name;
    const char *command, *marker;
    const char *fields{};
};

inline constexpr const char *ranges[] = {"protect1",  "protect2",  "protect4",  "protect8",
                                         "protect15", "protect16", "protect32", "protect64",
                                         "snapshot1", "snapshot32"};

inline void for_ranges(auto fn) {
    for (auto range : ranges)
        for (auto role : {"writer", "readers"})
            for (auto percentile : {"p50", "p95", "p99"})
                fn(std::string(range), std::string(role) + "_" + percentile);
}

inline constexpr std::array tls_groups{"empty", "get", "cq", "id"};

inline constexpr const char *async_fields = "rpc_per_gtsc,frames,enters,p50,p95,p99";
inline constexpr const char *heap_fields = "samples,worst_lane,p50,p95,p99";

inline constexpr const char *wait_fields =
    "lanes,samples,wakes,retries,p50,p95,p99,p999,max_tsc,worst_lane_p99";

inline const Scenario &scenario_for(const std::string &workload) {
    static constexpr Scenario scenarios[] = {
        {"threadlife", "sysbench threadlife", "THREADLIFE", threadlife_fields},
        {"thread_remote", "sysbench thread_remote", "THREADLIFE", threadlife_fields},
        {"lifegroup", "lifegroup", "LIFEGROUP", lifegroup_fields},
        {"async_drain", "asyncbench drain", "DRAIN", "p50,p95,p99"},
        {"async_call1", "asyncbench call1", "ASYNC", async_fields},
        {"async_ring1", "asyncbench ring1", "ASYNC", async_fields},
        {"async_scope1", "asyncbench scope1", "ASYNC", async_fields},
        {"async_call2", "asyncbench call2", "ASYNC", async_fields},
        {"async_ring2", "asyncbench ring2", "ASYNC", async_fields},
        {"async_scope2", "asyncbench scope2", "ASYNC", async_fields},
        {"async_ring4", "asyncbench ring4", "ASYNC", async_fields},
        {"async_scope4", "asyncbench scope4", "ASYNC", async_fields},
        {"async_ringmix", "asyncbench ringmix", "ASYNC", async_fields},
        {"async_scopemix", "asyncbench scopemix", "ASYNC", async_fields},
        {"heap_same", "heapbench same", "HEAP", heap_fields},
        {"heap_mixed", "heapbench mixed", "HEAP", heap_fields},
        {"heap_remote", "heapbench remote", "HEAP", heap_fields},
        {"heap_pages", "heapbench pages", "HEAP", heap_fields},
        {"heap_shifted", "heapbench shifted", "HEAP", heap_fields},
        {"holdout_a", "holdout a", "HOLDOUT", holdout_fields},
        {"holdout_b", "holdout b", "HOLDOUT", holdout_fields},
        {"holdout_c", "holdout c", "HOLDOUT", holdout_fields},
        {"holdout_d", "holdout d", "HOLDOUT", holdout_fields},
        {"holdout_e", "holdout e", "HOLDOUT", holdout_fields},
        {"holdout_f", "holdout f", "HOLDOUT", holdout_fields},
        {"solo", "interference solo", "INTERFERENCE", interference_fields},
        {"interference", "interference", "INTERFERENCE", interference_fields},
        {"workers", "channels workers", "FANIN", "rpc_per_gtsc,p50,p95,p99"},
        {"fanin", "channels fanin", "FANIN", "rpc_per_gtsc,p50,p95,p99"},
        {"fanin_grants", "channels fanin grants", "FANIN", "rpc_per_gtsc,p50,p95,p99"},
        {"grants", "channels grants", "CHANNELS", "rpc_per_gtsc,p50,p95,p99"},
        {"handles", "parallel handles", "HANDLES"},
        {"siblings", "parallel siblings", "SIBLINGS"},
        {"channels", "channels", "CHANNELS", "rpc_per_gtsc,p50,p95,p99"},
        {"cross", "channels cross", "CHANNELS", "rpc_per_gtsc,p50,p95,p99"},
        {"subjects", "channels subjects", "CHANNELS", "rpc_per_gtsc,p50,p95,p99"},
        {"sparse", "sparse", "SPARSE"},
        {"stride", "sparse stride", "STRIDE"},
        {"targets", "targets", "TARGETS"},
        {"aliases", "aliases", "ALIASES"},
        {"sweep", "vmparallel sweep", "SWEEP"},
        {"reclaim", "parallel reclaim", "RECLAIM"},
        {"parallel", "parallel", "PARALLEL", "snapshots,writes,echoes"},
        {"streams", "streams", "STREAMS", "echo,tmpfs"},
        {"tables", "vmtest tables", "TABLES", "dense_add,dense_drop,sparse_add,sparse_drop,share"},
        {"contend", "contend", "CONTEND",
         "busy,ipc_tsc,yield_tsc,wake_tsc,ipc_p50,ipc_p95,ipc_p99,"
         "yield16_p50,yield16_p95,yield16_p99,wake_p50,wake_p95,wake_p99"},
        {"relays", "relays", "RELAYS", "retries,p50,p95,p99"},
        {"wait_small", "waitset small", "WAITSET", wait_fields},
        {"wait_dense", "waitset dense", "WAITSET", wait_fields},
        {"wait_collide", "waitset collide", "WAITSET", wait_fields},
        {"wait_cluster", "waitset cluster", "WAITSET", wait_fields},
        {"wait_hot", "waitset hot", "WAITSET", wait_fields},
        {"wait_parallel", "waitset parallel", "WAITSET", wait_fields},
        {"wait_isolated", "waitset isolated", "WAITSET", wait_fields},
        {"wait_alias", "waitset alias", "WAITSET", wait_fields},
        {"wait_stagger", "waitset stagger", "WAITSET", wait_fields},
        {"holes", "vmparallel holes", "HOLES",
         "p50,p95,p99,batches,drains,targets,ipis,full,departures"},
        {"unchanged", "vmparallel unchanged", "UNCHANGED",
         "protect_p50,protect_p95,protect_p99,protect_batches,protect_drains,"
         "snapshot_p50,snapshot_p95,snapshot_p99,snapshot_batches,snapshot_drains,"
         "unmap_p50,unmap_p95,unmap_p99,unmap_batches,unmap_drains"},
        {"fine", "deadlines fine", "FINE", "p50_ns,p95_ns,p99_ns"},
        {"timers", "deadlines idle", "TIMERS", "elapsed_ns,irqs,stable"},
        {"deadlines", "deadlines", "DEADLINES", "p50_ms,p95_ms,p99_ms,p50_ns,p95_ns,p99_ns"},
        {"tls", "tls", "TLS"},
        {"base", "sysbench base", "BASE",
         "same_p50,same_p95,same_p99,changed_p50,changed_p95,changed_p99,same_tsc"},
        {"transfer", "dispatch transfer", "TRANSFER", "p50,p95,p99"},
        {"dispatch", "dispatch", "DISPATCH", "p50,p95,p99"},
        {"shoot", "vmparallel shoot", "SHOOT", "p50,p95,p99"}};
    const auto *scenario = std::ranges::find(scenarios, workload, &Scenario::name);
    require(scenario != std::end(scenarios), "unknown XCORE_WORKLOAD " + workload);

    return *scenario;
}

// Both release timings and lock profiles must complete the same work.
// The caller decides whether to retain the validated sample.
inline void check_sample(std::string_view workload, std::string_view text, unsigned long cpus,
                         auto emit) {
    if (workload == "threadlife" || workload == "thread_remote") {
        return emit(threadlife_sample(text, cpus, workload == "thread_remote"));
    }
    if (workload == "async_drain")
        return emit(drain_sample(text));
    if (workload.starts_with("async_"))
        return emit(async_sample(workload, text, cpus));
    if (workload.starts_with("heap_"))
        return emit(heap_sample(text, cpus));
    if (workload == "lifegroup") {
        return emit(lifegroup_sample(text, cpus));
    }
    if (workload.starts_with("holdout_")) {
        return emit(holdout_sample(text, cpus, workload.back()));
    }
    if (workload == "solo" || workload == "interference") {
        return emit(interference_sample(text, cpus, workload == "interference"));
    }
    if (workload == "handles" || workload == "siblings") {
        return emit(handle_sample(text, cpus));
    }
    if (workload == "workers" || workload == "fanin" || workload == "fanin_grants") {
        return emit(channel_sample(text, cpus, true, workload == "fanin_grants", true));
    }
    if (workload == "subjects") {
        require(field(text, "queries=") == field(text, "completed="), "missing subject checks");
        return emit(channel_sample(text, cpus, true));
    }
    if (workload == "channels" || workload == "cross" || workload == "grants") {
        return emit(channel_sample(text, cpus, workload != "channels", workload == "grants"));
    }
    if (workload == "reclaim") {
        return emit(reclaim_sample(text, cpus));
    }
    if (workload == "tls") {
        require(field(text, "samples=") == 512 && field(text, "batch=") == 64,
                "incomplete TLS batch");
        std::array<uint64_t, tls_groups.size() * 3> values{};
        unsigned pos = 0;
        for (auto group : tls_groups)
            for (auto suffix : {"_p50=", "_p95=", "_p99="}) {
                const auto value = field(text, std::string(group) + suffix);
                require(value && (pos % 3 == 0 || values[pos - 1] <= value), "invalid TLS latency");
                values[pos++] = value;
            }
        return emit(values);
    }
    if (workload == "base") {
        std::array row{field(text, "same_p50="),    field(text, "same_p95="),
                       field(text, "same_p99="),    field(text, "changed_p50="),
                       field(text, "changed_p95="), field(text, "changed_p99="),
                       field(text, "same_tsc=")};
        require(field(text, "samples=") == 1024 && field(text, "loops=") == 4096 && row[0] &&
                    row[0] <= row[1] && row[1] <= row[2] && row[3] && row[3] <= row[4] &&
                    row[4] <= row[5] && row[6],
                "invalid thread base measurements");
        return emit(row);
    }
    if (workload.starts_with("wait_")) {
        const bool distributed = workload == "wait_parallel" || workload == "wait_isolated" ||
                                 workload == "wait_alias" || workload == "wait_stagger";
        const auto lanes = distributed ? cpus : 1ul;
        const auto samples = workload == "wait_small"     ? 2048ul
                             : workload == "wait_hot"     ? 1152ul
                             : workload == "wait_stagger" ? lanes * 1216
                             : distributed                ? lanes * 1024
                                                          : 1536ul;
        std::array row{field(text, "lanes="),   field(text, "samples="),
                       field(text, "wakes="),   field(text, "retries="),
                       field(text, "p50="),     field(text, "p95="),
                       field(text, "p99="),     field(text, "p999="),
                       field(text, "max_tsc="), field(text, "worst_lane_p99=")};
        require(field(text, "cpus=") == cpus && row[0] == lanes && row[1] == samples &&
                    row[2] == samples * (workload == "wait_hot" ? 8 : 1) && row[4] &&
                    std::is_sorted(row.begin() + 4, row.begin() + 9) && row[9] >= row[6] &&
                    row[9] <= row[8],
                "incomplete wait population or invalid wake latency");
        return emit(row);
    }
    if (workload == "relays") {
        return emit(relay_sample(text, cpus));
    }
    if (workload == "holes") {
        std::array row{field(text, "p50="),     field(text, "p95="),    field(text, "p99="),
                       field(text, "batches="), field(text, "drains="), field(text, "targets="),
                       field(text, "ipis="),    field(text, "full="),   field(text, "departures=")};
        require(field(text, "cpus=") == cpus && field(text, "samples=") == 128 && row[0] &&
                    std::is_sorted(row.begin(), row.begin() + 3) && row[3] + row[4] &&
                    row[3] + row[4] <= 128 && row[5] <= (cpus - 1) * (row[3] + row[4]) &&
                    row[5] >= row[3] + row[4] && row[6] >= row[3] && row[6] <= row[5] &&
                    row[7] <= row[3] && row[8] <= row[5],
                "incomplete sparse retirement or invalid TLB accounting");
        return emit(row);
    }
    if (workload == "unchanged") {
        return emit(unchanged_sample(text));
    }
    if (workload == "fine")
        return emit(fine_sample(text, cpus));
    if (workload == "timers")
        return emit(timer_sample(text));
    if (workload == "deadlines") {
        return emit(deadline_sample(text, cpus));
    }
    if (workload == "sparse" || workload == "stride") {
        return emit(sparse_sample(text, cpus));
    }
    if (workload == "targets") {
        return emit(target_sample(text, cpus));
    }
    if (workload == "aliases") {
        return emit(alias_sample(text, cpus));
    }
    if (workload == "sweep") {
        require(field(text, "samples=") == 128, "incomplete shootdown sweep");
        unsigned i = 0;
        std::array<uint64_t, std::size(ranges) * 6> values{};
        for_ranges([&](const auto &range, const auto &key) {
            const auto value = field(output_row(text, range + " "), key + "=");
            require(value && (i % 3 == 0 || values[i - 1] <= value), "invalid shootdown latency");
            values[i++] = value;
        });
        return emit(values);
    }
    if (workload == "contend") {
        return emit(contention_sample(text, cpus));
    }
    if (workload == "transfer") {
        return emit(transfer_sample(text, cpus));
    }
    if (workload == "dispatch" || workload == "shoot") {
        return emit(dispatch_sample(text, cpus, workload == "shoot"));
    }

    if (workload == "tables")
        return emit(table_sample(text));
    if (workload == "streams")
        return emit(stream_sample(text));
    require(workload == "parallel", "missing workload check");
    emit(parallel_sample(text, cpus));
}

inline void run_sample(Guest &guest, const Scenario &scenario, auto emit) {
    const auto text = scenario.name == "tables" ? guest.expect(scenario.command, "TABLES PASS")
                                                : guest.sample(scenario.command, scenario.marker);
    const auto elapsed = field(text, "elapsed_tsc=");
    require(elapsed, "no elapsed ticks");
    check_sample(scenario.name, text, guest.cpus(),
                 [&](const auto &values) { emit(elapsed, values); });
}

inline void check_sample(Guest &guest, const std::string &name) {
    run_sample(guest, scenario_for(name), [](auto, const auto &) {});
}

inline std::string steady_resources(Guest &guest) {
    // Fault in the shell's statistics formatter before sampling free pages.
    guest.expect("stats", "cpus=");
    return guest.command("stats");
}

inline void check_resources(std::string_view before, std::string_view after) {
    for (const auto *name :
         {"processes=", "threads=", "free_pages=", "regions=", "handles=", "in_flight="})
        require(field(before, name) == field(after, name),
                std::string("resource drift in ") + name);
}
} // namespace checks
