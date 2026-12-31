#include "../kernel/diag/contention.hpp"
#include "../tests/qemu/contention.hpp"
#include <cstring>
#include <cstdlib>

int main(int argc, char **argv) try {
    using namespace checks;
    using namespace kernel::contention;
    require(argc > 5, "use xmake run locks");
    std::signal(SIGPIPE, SIG_IGN);
    alarm(180);
    Config config{argv[1], argv[2], argv[3], argv[4], {}, {"qemu-system-x86_64"}};
    auto machine = reserve_machine(config);
    config.qemu.insert(config.qemu.end(), argv + 5, argv + argc);
    Guest guest(config);
    guest.boot(config.cpus);
    const auto *selected = std::getenv("XCORE_WORKLOAD");
    const std::string workload = selected ? selected : "mixed";
    for (unsigned round = 0; round < 3; ++round) {
        if (workload == "fanin" || workload == "fanin_grants") {
            const auto grants = workload == "fanin_grants";
            const auto command = grants ? "channels fanin grants" : "channels fanin";
            channel_sample(guest.expect(command, "FANIN PASS cpus=" + config.cpus),
                           std::stoul(config.cpus), true, grants, true);
            continue;
        }
        if (workload == "grants") {
            channel_sample(guest.expect("channels grants", "CHANNELS PASS cpus=" + config.cpus),
                           std::stoul(config.cpus), true, true);
            continue;
        }
        if (workload == "handles" || workload == "siblings") {
            const auto marker =
                workload == "handles" ? "HANDLES PASS cpus=" : "SIBLINGS PASS cpus=";
            handle_sample(guest.expect("parallel " + workload, marker + config.cpus),
                          std::stoul(config.cpus));
            continue;
        }
        if (workload == "channels" || workload == "cross") {
            guest.expect(workload == "channels" ? "channels" : "channels cross",
                         "CHANNELS PASS cpus=" + config.cpus);
            continue;
        }
        if (workload == "targets") {
            guest.expect("targets", "TARGETS PASS cpus=" + config.cpus);
            continue;
        }
        if (workload == "stride") {
            guest.expect("sparse stride", "STRIDE PASS cpus=" + config.cpus);
            continue;
        }
        if (workload == "sparse") {
            guest.expect("sparse", "SPARSE PASS cpus=" + config.cpus);
            continue;
        }
        if (workload == "shoot") {
            guest.expect("vmparallel shoot", "SHOOT PASS cpus=" + config.cpus);
            continue;
        }
        if (workload == "reclaim" || workload == "parallel") {
            if (workload == "reclaim")
                reclaim_sample(guest.expect("parallel reclaim", "RECLAIM PASS cpus=" + config.cpus),
                               std::stoul(config.cpus));
            else
                guest.expect("parallel", "PARALLEL PASS cpus=" + config.cpus);
            continue;
        }
        if (workload == "relays") {
            guest.expect("relays", "RELAYS PASS cpus=" + config.cpus);
            continue;
        }
        if (workload == "retire") {
            contains(guest.expect("retire", "RETIRE PASS cpus=" + config.cpus),
                     "rounds=12 joins=12 stops=12 replies=144");
            continue;
        }
        if (workload == "streams" || workload == "dispatch") {
            const auto marker =
                workload == "streams" ? "STREAMS PASS cpus=" : "DISPATCH PASS cpus=";
            guest.expect(workload, marker + config.cpus);
            continue;
        }
        if (workload == "deadlines") {
            guest.expect("deadlines", "DEADLINES PASS cpus=" + config.cpus);
            continue;
        }
        if (workload == "aliases") {
            guest.expect("aliases", "ALIASES PASS cpus=" + config.cpus);
            continue;
        }
        if (workload == "contend") {
            guest.expect("contend", "CONTEND PASS cpus=" + config.cpus);
            continue;
        }
        require(workload == "mixed", "unknown XCORE_WORKLOAD " + workload);
        guest.expect("contend", "CONTEND PASS cpus=" + config.cpus);
        guest.expect("parallel", "PARALLEL PASS cpus=" + config.cpus);
        guest.expect("streams", "STREAMS PASS cpus=" + config.cpus);
        guest.expect("vmparallel", "VMPARALLEL PASS cpus=" + config.cpus);
    }
    guest.shutdown();
    std::ifstream source(config.path(".log"), std::ios::binary);
    std::string bytes(std::istreambuf_iterator<char>{source}, {});
    const auto pos = bytes.find("XCLOCKS");
    require(pos != bytes.npos && bytes.size() - pos == sizeof(Report), "missing lock report");
    Report report;
    std::memcpy(&report, bytes.data() + pos, sizeof(report));

    constexpr const char *names[] = {"scheduler", "vm",      "region", "pool",
                                     "frames",    "handles", "route",  "word"};
    static_assert(std::size(names) == groups);
    std::cout
        << "accelerator,cpus,group,acquired,queued,try_busy,wait_tsc,held_tsc,max_wait,max_hold";
    for (const auto *name : names)
        std::cout << ",under_" << name;
    std::cout << '\n';
    for (unsigned i = 0; i < groups; ++i) {
        const auto &m = report.metrics[i];
        require(m.taken >= m.queued && m.wait_tsc >= m.longest_wait && m.held_tsc >= m.longest_hold,
                "inconsistent lock records");
        std::cout << config.accelerator << ',' << config.cpus << ',' << names[i] << ',' << m.taken
                  << ',' << m.queued << ',' << m.missed << ',' << m.wait_tsc << ',' << m.held_tsc
                  << ',' << m.longest_wait << ',' << m.longest_hold;
        for (const auto count : m.under)
            std::cout << ',' << count;
        std::cout << '\n';
    }
    return 0;
} catch (const std::exception &error) {
    std::cerr << "lock profile failed: " << error.what() << '\n';
    return 1;
}
