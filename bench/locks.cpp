#include "../kernel/diag/contention.hpp"
#include "../tests/qemu/contention.hpp"
#include "../tests/qemu/interference.hpp"
#include "../tests/qemu/threadlife.hpp"
#include <cstddef>
#include <cstring>
#include <cstdlib>

namespace {
using namespace kernel::contention;
using checks::require;

Report read_report(std::string_view bytes, unsigned cpus) {
    const auto start = bytes.find(std::string_view("XCDRAIN", 8));
    require(start != bytes.npos, "missing closure report");
    bytes.remove_prefix(start);
    const auto read = [&]<class T>(T &record, usize count = sizeof(T)) {
        require(count <= sizeof(T) && bytes.size() >= count, "truncated lock profile");
        std::memcpy(&record, bytes.data(), count);
        bytes.remove_prefix(count);
    };

    DrainHeader header;
    read(header);
    // The C1 report ended just before the extension counter.
    require(
        cpus && header.cpu_count == cpus &&
            (header.row_bytes == offsetof(Drain, extensions) || header.row_bytes == sizeof(Drain)),
        "invalid closure header");
    using Count = unsigned __int128;
    Count acquisitions = 0;
    for (unsigned i = 0; i < cpus; ++i) {
        Drain row{};
        read(row, header.row_bytes);
        require((!row.extensions || row.extensions < row.closures) &&
                    row.contended <= row.closures && row.contended <= row.observed &&
                    row.observed <= Count(row.contended) * (cpus - 1) &&
                    row.max_close_tsc <= row.close_tsc &&
                    row.close_tsc <= Count(row.max_close_tsc) * row.closures,
                "inconsistent closure counts");
        acquisitions += Count(row.closures - row.extensions) + row.try_close_busy;
    }
    Report report;
    read(report);
    require(!std::memcmp(report.signature, "XCLOCKS", 8) && bytes.empty(), "invalid lock report");
    // Every granted ticket leads to one initial closure or a failed try_close.
    // The shutdown ticket is held during the dump, so its hold time
    // is still open even though its closure is already accounted for.
    require(acquisitions && acquisitions == report.metrics[unsigned(Group::scheduler)].taken,
            "closure counts disagree with scheduler tickets");
    return report;
}
} // namespace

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
        if (workload == "threadlife" || workload == "thread_remote") {
            threadlife_sample(
                guest.expect("sysbench " + workload, "THREADLIFE PASS cpus=" + config.cpus),
                std::stoul(config.cpus), workload == "thread_remote");
            continue;
        }
        if (workload == "lifegroup") {
            lifegroup_sample(guest.expect("lifegroup", "LIFEGROUP PASS cpus=" + config.cpus),
                             std::stoul(config.cpus));
            continue;
        }
        if (workload == "solo" || workload == "interference") {
            const auto churn = workload == "interference";
            const auto command = churn ? "interference" : "interference solo";
            interference_sample(guest.expect(command, "INTERFERENCE PASS cpus=" + config.cpus),
                                std::stoul(config.cpus), churn);
            continue;
        }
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
        if (workload == "transfer") {
            transfer_sample(guest.expect("dispatch transfer", "TRANSFER PASS cpus=" + config.cpus),
                            std::stoul(config.cpus));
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
    const auto report = read_report(bytes, std::stoul(config.cpus));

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
