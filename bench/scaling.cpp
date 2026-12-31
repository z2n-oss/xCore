#include "../tests/qemu/contention.hpp"
#include "../tests/qemu/holdout.hpp"
#include "../tests/qemu/interference.hpp"
#include "../tests/qemu/threadlife.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>

int main(int argc, char **argv) try {
    using namespace checks;
    require(argc > 5, "use xmake run scaling");
    std::signal(SIGPIPE, SIG_IGN);
    alarm(180);
    Config config{argv[1], argv[2], argv[3], argv[4], {}, {"qemu-system-x86_64"}};
    auto machine = reserve_machine(config);
    config.qemu.insert(config.qemu.end(), argv + 5, argv + argc);
    Guest guest(config);
    guest.boot(config.cpus);
    const char *selected = std::getenv("XCORE_WORKLOAD");
    const std::string workload = selected ? selected : "parallel";

    struct Scenario {
        const char *name, *command, *marker, *fields;
    };

    constexpr const char *ranges[] = {"protect1",  "protect2",  "protect4",  "protect8",
                                      "protect15", "protect16", "protect32", "protect64",
                                      "snapshot1", "snapshot32"};
    const auto for_ranges = [&](auto fn) {
        for (auto range : ranges)
            for (auto role : {"writer", "readers"})
                for (auto percentile : {"p50", "p95", "p99"})
                    fn(std::string(range), std::string(role) + "_" + percentile);
    };
    std::string sweep_fields;
    for_ranges([&](const auto &range, const auto &key) {
        if (!sweep_fields.empty())
            sweep_fields += ',';
        sweep_fields += range + "_" + key;
    });

    const auto fields = [](const auto &groups) {
        std::string columns;
        for (auto group : groups)
            for (auto suffix : {"_p50", "_p95", "_p99"}) {
                if (!columns.empty())
                    columns += ',';
                columns += std::string(group) + suffix;
            }
        return columns;
    };
    constexpr std::array tls_groups{"empty", "get", "cq", "id"};
    const auto tls_fields = fields(tls_groups);
    const auto alias_fields = fields(alias_groups);
    const auto sparse_fields = fields(sparse_groups);
    const auto handle_fields = fields(handle_groups);
    const auto reclaim_fields = fields(reclaim_groups);
    const auto cpus = std::stoul(config.cpus);
    std::string target_columns;
    for (unsigned n = 1; n < cpus; ++n)
        for (auto key : target_fields) {
            if (!target_columns.empty())
                target_columns += ',';
            target_columns += "targets" + std::to_string(n) + "_" + key;
        }
    const Scenario scenarios[] = {
        {"threadlife", "sysbench threadlife", "THREADLIFE", threadlife_fields},
        {"thread_remote", "sysbench thread_remote", "THREADLIFE", threadlife_fields},
        {"lifegroup", "lifegroup", "LIFEGROUP", lifegroup_fields},
        {"holdout_a", "holdout a", "HOLDOUT", holdout_fields},
        {"holdout_b", "holdout b", "HOLDOUT", holdout_fields},
        {"holdout_c", "holdout c", "HOLDOUT", holdout_fields},
        {"holdout_d", "holdout d", "HOLDOUT", holdout_fields},
        {"holdout_e", "holdout e", "HOLDOUT", holdout_fields},
        {"holdout_f", "holdout f", "HOLDOUT", holdout_fields},
        {"solo", "interference solo", "INTERFERENCE", interference_fields},
        {"interference", "interference", "INTERFERENCE", interference_fields},
        {"fanin", "channels fanin", "FANIN", "rpc_per_gtsc,p50,p95,p99"},
        {"fanin_grants", "channels fanin grants", "FANIN", "rpc_per_gtsc,p50,p95,p99"},
        {"grants", "channels grants", "CHANNELS", "rpc_per_gtsc,p50,p95,p99"},
        {"handles", "parallel handles", "HANDLES", handle_fields.c_str()},
        {"siblings", "parallel siblings", "SIBLINGS", handle_fields.c_str()},
        {"channels", "channels", "CHANNELS", "rpc_per_gtsc,p50,p95,p99"},
        {"cross", "channels cross", "CHANNELS", "rpc_per_gtsc,p50,p95,p99"},
        {"sparse", "sparse", "SPARSE", sparse_fields.c_str()},
        {"stride", "sparse stride", "STRIDE", sparse_fields.c_str()},
        {"targets", "targets", "TARGETS", target_columns.c_str()},
        {"aliases", "aliases", "ALIASES", alias_fields.c_str()},
        {"sweep", "vmparallel sweep", "SWEEP", sweep_fields.c_str()},
        {"reclaim", "parallel reclaim", "RECLAIM", reclaim_fields.c_str()},
        {"parallel", "parallel", "PARALLEL", "snapshots,writes,echoes,kernel_peak"},
        {"streams", "streams", "STREAMS", "echo,tmpfs"},
        {"tables", "vmtest tables", "TABLES", "dense_add,dense_drop,sparse_add,sparse_drop,share"},
        {"contend", "contend", "CONTEND",
         "busy,ipc_tsc,yield_tsc,wake_tsc,ipc_p50,ipc_p95,ipc_p99,"
         "yield16_p50,yield16_p95,yield16_p99,wake_p50,wake_p95,wake_p99"},
        {"relays", "relays", "RELAYS", "retries,p50,p95,p99"},
        {"unchanged", "vmparallel unchanged", "UNCHANGED",
         "protect_p50,protect_p95,protect_p99,protect_batches,protect_drains,"
         "snapshot_p50,snapshot_p95,snapshot_p99,snapshot_batches,snapshot_drains,"
         "unmap_p50,unmap_p95,unmap_p99,unmap_batches,unmap_drains"},
        {"deadlines", "deadlines", "DEADLINES", "p50_ms,p95_ms,p99_ms"},
        {"tls", "tls", "TLS", tls_fields.c_str()},
        {"base", "sysbench base", "BASE",
         "same_p50,same_p95,same_p99,changed_p50,changed_p95,changed_p99,same_tsc"},
        {"transfer", "dispatch transfer", "TRANSFER", "p50,p95,p99"},
        {"dispatch", "dispatch", "DISPATCH", "p50,p95,p99"},
        {"shoot", "vmparallel shoot", "SHOOT", "p50,p95,p99"}};
    const auto *scenario = std::ranges::find(scenarios, workload, &Scenario::name);
    require(scenario != std::end(scenarios), "unknown XCORE_WORKLOAD " + workload);
    const auto command = scenario->command;
    const auto success = workload == "tables"
                             ? "TABLES PASS pages=512 snapshots=32"
                             : std::string(scenario->marker) + " PASS cpus=" + config.cpus;
    if (workload.starts_with("holdout_"))
        holdout_sample(guest.expect(command, success), cpus, workload.back());
    else
        guest.expect(command, success);
    // Fault in the shell's statistics formatter before sampling free pages.
    guest.expect("stats", "cpus=" + config.cpus);
    const auto before = guest.command("stats");
    std::array<uint64_t, 9> samples{};
    std::cout << "accelerator,cpus,iteration,elapsed_tsc," << scenario->fields << '\n';
    const auto emit = [](const auto &values) {
        for (unsigned j = 0; j < values.size(); ++j)
            std::cout << (j ? "," : "") << values[j];
        std::cout << '\n';
    };
    for (unsigned i = 0; i < samples.size(); ++i) {
        const auto text = guest.expect(command, success);
        samples[i] = field(text, "elapsed_tsc=");
        require(samples[i], "no elapsed ticks");
        std::cout << config.accelerator << ',' << cpus << ',' << i + 1 << ',' << samples[i] << ',';
        if (workload == "threadlife" || workload == "thread_remote") {
            emit(threadlife_sample(text, cpus, workload == "thread_remote"));
            continue;
        }
        if (workload == "lifegroup") {
            emit(lifegroup_sample(text, cpus));
            continue;
        }
        if (workload.starts_with("holdout_")) {
            emit(holdout_sample(text, cpus, workload.back()));
            continue;
        }
        if (workload == "solo" || workload == "interference") {
            emit(interference_sample(text, cpus, workload == "interference"));
            continue;
        }
        if (workload == "handles" || workload == "siblings") {
            emit(handle_sample(text, cpus));
            continue;
        }
        if (workload == "fanin" || workload == "fanin_grants") {
            emit(channel_sample(text, cpus, true, workload == "fanin_grants", true));
            continue;
        }
        if (workload == "channels" || workload == "cross" || workload == "grants") {
            emit(channel_sample(text, cpus, workload != "channels", workload == "grants"));
            continue;
        }
        if (workload == "reclaim") {
            emit(reclaim_sample(text, cpus));
            continue;
        }
        if (workload == "tls") {
            require(field(text, "samples=") == 512 && field(text, "batch=") == 64,
                    "incomplete TLS batch");
            std::array<uint64_t, tls_groups.size() * 3> values{};
            unsigned pos = 0;
            for (auto group : tls_groups)
                for (auto suffix : {"_p50=", "_p95=", "_p99="}) {
                    const auto value = field(text, std::string(group) + suffix);
                    require(value && (pos % 3 == 0 || values[pos - 1] <= value),
                            "invalid TLS latency");
                    values[pos++] = value;
                }
            emit(values);
            continue;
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
            emit(row);
            continue;
        }
        if (workload == "relays") {
            emit(relay_sample(text, cpus));
            continue;
        }
        if (workload == "unchanged") {
            emit(unchanged_sample(text));
            continue;
        }
        if (workload == "deadlines") {
            emit(deadline_sample(text, cpus));
            continue;
        }
        if (workload == "sparse" || workload == "stride") {
            emit(sparse_sample(text, cpus));
            continue;
        }
        if (workload == "targets") {
            emit(target_sample(text, cpus));
            continue;
        }
        if (workload == "aliases") {
            emit(alias_sample(text, cpus));
            continue;
        }
        if (workload == "sweep") {
            require(field(text, "samples=") == 128, "incomplete shootdown sweep");
            unsigned i = 0;
            std::array<uint64_t, std::size(ranges) * 6> values{};
            for_ranges([&](const auto &range, const auto &key) {
                auto pos = text.find(range + " ");
                require(pos != text.npos, "missing shootdown range");
                const auto value = field(text.substr(pos, text.find('\n', pos) - pos), key + "=");
                require(value && (i % 3 == 0 || values[i - 1] <= value),
                        "invalid shootdown latency");
                values[i++] = value;
            });
            emit(values);
            continue;
        }
        if (workload == "contend") {
            emit(contention_sample(text, cpus));
            continue;
        }
        if (workload == "transfer") {
            emit(transfer_sample(text, cpus));
            continue;
        }
        if (workload == "dispatch" || workload == "shoot") {
            emit(dispatch_sample(text, cpus, workload == "shoot"));
            continue;
        }
        if (workload == "tables") {
            uint64_t total = 0;
            for (const auto *name : {"dense_add=", "dense_drop=", "sparse_add=", "sparse_drop="}) {
                const auto value = field(text, name);
                require(value, "missing table timing");
                total += value;
                std::cout << value << ',';
            }
            const auto share = field(text, "share=");
            require(share && total + share == samples[i], "incorrect sum of table timings");
            std::cout << share << '\n';
            continue;
        }
        if (workload == "streams") {
            const auto echo = field(text, "echo=");
            const auto tmpfs = field(text, "tmpfs=");
            require(echo == 32768 && tmpfs == 32768, "incomplete stream");
            std::cout << echo << ',' << tmpfs << '\n';
            continue;
        }
        const auto snapshots = field(text, "snapshots=");
        const auto writes = field(text, "writes=");
        const auto echoes = field(text, "echoes=");
        require(snapshots == cpus * 16 && writes == cpus * 4096 && echoes == cpus * 16,
                "workload mismatch");
        std::cout << snapshots << ',' << writes << ',' << echoes << ',';
        // Permit comparisons with images from before kernel overlap counters.
        if (text.contains(" kernel_parallel_peak="))
            std::cout << field(text, " kernel_parallel_peak=");
        std::cout << '\n';
    }
    const auto after = guest.command("stats");
    for (const auto *name :
         {"processes=", "threads=", "free_pages=", "regions=", "handles=", "in_flight="})
        require(field(before, name) == field(after, name),
                std::string("resource drift in ") + name);
    guest.shutdown();
    std::ranges::sort(samples);
    std::cerr << "Median elapsed ticks for " << workload << " on " << cpus
              << " CPUs = " << samples[4] << '\n';
    return 0;
} catch (const std::exception &error) {
    std::cerr << "scaling benchmark failed: " << error.what() << '\n';
    return 1;
}
