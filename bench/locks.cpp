#include "../kernel/diag/contention.hpp"
#include "guest/workloads.hpp"
#include <cstddef>
#include <cstring>
#include <cstdlib>

namespace {
using namespace kernel::contention;
using checks::require;

Report read_report(std::string_view bytes, unsigned cpus) {
    const auto start = bytes.find(std::string_view("XCSCOPE", 8));
    require(start != bytes.npos, "missing closure report");
    bytes.remove_prefix(start);
    const auto read = [&](auto &record) {
        require(bytes.size() >= sizeof(record), "truncated lock profile");
        std::memcpy(&record, bytes.data(), sizeof(record));
        bytes.remove_prefix(sizeof(record));
    };

    DrainHeader header;
    read(header);
    require(cpus && header.cpu_count == cpus && header.row_bytes == sizeof(Drain),
            "invalid closure header");
    using Count = unsigned __int128;
    Count acquisitions = 0;
    for (unsigned i = 0; i < cpus; ++i) {
        Drain row{};
        read(row);
        require((!row.extensions || row.extensions < row.closures) &&
                    row.contended <= row.closures && row.contended <= row.observed &&
                    row.observed <= Count(row.contended) * (cpus - 1) &&
                    row.max_close_tsc <= row.close_tsc &&
                    row.close_tsc <= Count(row.max_close_tsc) * row.closures,
                "inconsistent closure counts");
        acquisitions += row.closures - row.extensions;
    }
    Report report;
    read(report);
    require(!std::memcmp(report.signature, "XCLOCKS", 8) && bytes.empty(), "invalid lock report");
    // Every granted ticket leads to one initial closure.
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
    guest.boot();
    const auto *selected = std::getenv("XCORE_WORKLOAD");
    const bool overlap = config.mode == "overlap";
    const std::string workload = overlap ? "parallel" : selected ? selected : "mixed";
    const bool acceptance = workload.starts_with("holdout_");
    std::string before;
    for (unsigned round = 0; round < 3; ++round) {
        if (workload == "mixed") {
            for (const auto *part : {"contend", "parallel", "streams"})
                check_sample(guest, part);
            check_revocation(guest);
        } else if (workload == "retire") {
            check_retirement(guest);
        } else {
            check_sample(guest, workload);
        }
        if (acceptance && !round)
            before = steady_resources(guest);
    }
    if (acceptance)
        check_resources(before, guest.command("stats"));
    guest.shutdown();
    std::ifstream source(config.path(".log"), std::ios::binary);
    std::string bytes(std::istreambuf_iterator<char>{source}, {});
    const auto cpus = guest.cpus();
    const auto report = read_report(bytes, cpus);
    if (overlap) {
        const auto peak = logged_hex(bytes, "xCore: snapshot peak=0x");
        require(peak && peak <= cpus, "invalid snapshot peak");
        if (config.accelerator == "kvm")
            require(peak >= 2, "no overlapping kernel snapshot walks");
        std::cout << "Peak concurrent snapshot walks " << peak << '\n';
        return 0;
    }

    constexpr const char *names[] = {"scheduler", "vm",      "region", "pool",
                                     "frames",    "handles", "route",  "word",
                                     "timer",     "control", "device", "directory"};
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
