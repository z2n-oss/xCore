#include "../tests/guest.hpp"
#include <algorithm>
#include <array>

int main(int argc, char **argv) try {
    using namespace checks;
    require(argc > 5, "use xmake run scaling");
    std::signal(SIGPIPE, SIG_IGN);
    alarm(180);
    Config config{argv[1], argv[2], argv[3], argv[4], {}, {"qemu-system-x86_64"}};
    config.qemu.insert(config.qemu.end(), argv + 5, argv + argc);
    Guest guest(config);
    guest.boot(config.cpus);
    guest.expect("parallel", "PARALLEL PASS");
    // Fault in the shell's statistics formatter before sampling free pages.
    guest.expect("stats", "cpus=" + config.cpus);
    const auto before = guest.command("stats");
    const auto cpus = std::stoul(config.cpus);
    std::array<uint64_t, 9> samples{};
    std::cout << "accelerator,cpus,iteration,elapsed_tsc,snapshots,writes,echoes,kernel_peak\n";
    for (unsigned i = 0; i < samples.size(); ++i) {
        const auto text = guest.expect("parallel", "PARALLEL PASS cpus=" + config.cpus);
        const auto snapshots = field(text, "snapshots=");
        const auto writes = field(text, "writes=");
        const auto echoes = field(text, "echoes=");
        samples[i] = field(text, "elapsed_tsc=");
        require(snapshots == cpus * 16 && writes == cpus * 4096 && echoes == cpus * 16 &&
                    samples[i],
                "workload mismatch");
        std::cout << config.accelerator << ',' << cpus << ',' << i + 1 << ',' << samples[i] << ','
                  << snapshots << ',' << writes << ',' << echoes << ',';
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
    std::cerr << "Median elapsed ticks for " << cpus << " workers = " << samples[4] << '\n';
    return 0;
} catch (const std::exception &error) {
    std::cerr << "scaling benchmark failed: " << error.what() << '\n';
    return 1;
}
