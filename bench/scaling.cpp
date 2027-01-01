#include "guest/workloads.hpp"
#include <cstdlib>

namespace {
using namespace checks;

std::string columns(const Scenario &scenario, unsigned long cpus) {
    if (scenario.fields)
        return scenario.fields;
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

    const auto name = scenario.name;
    if (name == "aliases")
        return fields(alias_groups);
    if (name == "sparse" || name == "stride")
        return fields(sparse_groups);
    if (name == "handles" || name == "siblings")
        return fields(handle_groups);
    if (name == "reclaim")
        return fields(reclaim_groups);
    if (name == "tls")
        return fields(tls_groups);
    if (name == "targets") {
        std::string target_columns;
        for (unsigned n = 1; n < cpus; ++n)
            for (auto key : target_fields) {
                if (!target_columns.empty())
                    target_columns += ',';
                target_columns += "targets" + std::to_string(n) + "_" + key;
            }

        return target_columns;
    }
    require(name == "sweep", "missing workload columns");
    std::string sweep_fields;
    for_ranges([&](const auto &range, const auto &key) {
        if (!sweep_fields.empty())
            sweep_fields += ',';
        sweep_fields += range + "_" + key;
    });

    return sweep_fields;
}
} // namespace

int main(int argc, char **argv) try {
    using namespace checks;
    require(argc > 5, "use xmake run scaling");
    std::signal(SIGPIPE, SIG_IGN);
    alarm(180);
    Config config{argv[1], argv[2], argv[3], argv[4], {}, {"qemu-system-x86_64"}};
    auto machine = reserve_machine(config);
    config.qemu.insert(config.qemu.end(), argv + 5, argv + argc);
    Guest guest(config);
    guest.boot();
    const char *selected = std::getenv("XCORE_WORKLOAD");
    const std::string workload = selected ? selected : "parallel";

    const auto cpus = guest.cpus();
    const auto &scenario = scenario_for(workload);
    if (std::getenv("XCORE_AFTER_GROWTH"))
        check_population(guest);
    check_sample(guest, workload);
    const auto before = steady_resources(guest);
    std::array<uint64_t, 9> samples{};
    std::cout << "accelerator,cpus,iteration,elapsed_tsc," << columns(scenario, cpus) << '\n';
    for (unsigned i = 0; i < samples.size(); ++i) {
        run_sample(guest, scenario, [&](uint64_t elapsed, const auto &values) {
            samples[i] = elapsed;
            std::cout << config.accelerator << ',' << cpus << ',' << i + 1 << ',' << elapsed;
            for (const auto value : values)
                std::cout << ',' << value;
            std::cout << '\n';
        });
    }
    check_resources(before, guest.command("stats"));
    guest.shutdown();
    std::ranges::sort(samples);
    std::cerr << "Median elapsed ticks for " << workload << " on " << cpus
              << " CPUs = " << samples[4] << '\n';
    return 0;
} catch (const std::exception &error) {
    std::cerr << "scaling benchmark failed: " << error.what() << '\n';
    return 1;
}
