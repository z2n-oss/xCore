#include "fixtures.hpp"
#include <array>

namespace checks {
namespace {
using Resources = std::array<uint64_t, 6>;

Resources resources(std::string_view stats) {
    return {field(stats, "processes="), field(stats, "threads="), field(stats, "free_pages="),
            field(stats, "regions="),   field(stats, "handles="), field(stats, "in_flight=")};
}

void files(Guest &guest) {
    guest.expect("cat /boot/welcome.txt", "Welcome to xCore");
    guest.expect("cat /boot/NOTICE", "Z2N Open Source");
    guest.expect("cat /boot/LICENSE", "Apache License");
    guest.expect("write /boot/welcome.txt bad", "error: read-only");
    guest.expect("rm /boot/hello", "error: read-only");
    guest.expect("mkdir /boot/new", "error: read-only");
    guest.expect("ls /", "tmp/");
    guest.expect("cat /tmp/reboot", "error: not found");
    guest.quiet("mkdir /tmp/demo");
    guest.quiet("cd /tmp/demo");
    guest.expect("pwd", "/tmp/demo");
    guest.quiet("touch log");
    guest.expect("ls", "log  0 bytes");
    guest.quiet("write log first");
    guest.quiet("append log -second");
    guest.expect("cat ./log", "first-second");
    guest.expect("rmdir ../demo", "error: directory not empty");
    guest.expect("cd log", "error: not a directory");
    guest.expect("crash tmpfs", "tmpfs disconnected, replacement ready");
    guest.expect("cat log", "first-second");
    guest.quiet("write log replaced");
    guest.expect("cat log", "replaced");
    guest.quiet("rm log");
    guest.quiet("cd ..");
    guest.quiet("rmdir demo");
    guest.expect("ls demo", "error: not found");
    guest.quiet("write /tmp/reboot temporary");
    guest.quiet("cd /");
}

void recovery(Guest &guest) {
    guest.expect("crash echo", "echo disconnected, replacement ready");
    guest.expect("crash serial", "serial disconnected, replacement ready");
    guest.expect("crash shell", "Type 'help' for commands.");
    const auto tasks = guest.command("ps");
    for (const auto *service : {"tmpfs", "serial", "echo", "shell"})
        contains(tasks, std::string(service) + "  system  1");
    guest.expect("cat /tmp/reboot", "temporary");
    guest.expect("run init", "error: permission denied");
    guest.expect("run welcome.txt", "error: invalid executable");
    guest.expect("run missing", "error: not found");
    guest.expect("fault io", "fault vector=13");
    guest.expect("fault page", "fault vector=14");
    guest.expect("fault nx", "fault vector=14");
    guest.expect("fault text", "fault vector=14");
    guest.expect("fault invalid", "fault vector=6");
    guest.expect("hello recovered", "Hello, recovered!");
}

void preempt(Guest &guest) {
    const auto before = guest.command("stats");
    uint64_t pids[3]{};
    for (auto &pid : pids)
        pid = field(guest.command("bg spin"), "started pid=");
    const auto tasks = guest.expect("ps", "spin  app");
    for (auto pid : pids)
        contains(tasks, std::to_string(pid) + "  spin  app");
    const auto active = guest.command("stats");
    require(field(active, "processes=") == field(before, "processes=") + 3 &&
                field(active, "preemptions=") > field(before, "preemptions="),
            "three CPU-bound tasks did not run under preemption");
    for (auto pid : pids)
        guest.quiet("kill " + std::to_string(pid));
    guest.expect("hello collected", "Hello, collected!");
    require(guest.command("ps").find("spin  app") == std::string::npos,
            "background process survived kill");
}

void applications(Guest &guest) {
    guest.expect("selftest", "SELFTEST PASS");
    guest.expect("vmtest", "VM PASS");
    guest.expect("forktest", "FORK PASS");
    const auto output = guest.expect("dynamic", "DYNAMIC PASS");
    contains(output, "DYNAMIC FINI PASS");
}

void stress(Guest &guest, const Config &config) {
    const auto cpus = std::stoul(config.cpus);
    applications(guest);
    guest.expect("smp", "SMP PASS");
    guest.expect("stats", "cpus=" + config.cpus);
    const auto before = guest.command("stats");
    for (unsigned round = 0; round < 2; ++round) {
        applications(guest);
        auto output = guest.expect("smp stress", "SMP PASS cpus=" + config.cpus);
        require(field(output, "rounds=") == 32 && field(output, "increments=") == cpus * 32 * 256 &&
                    field(output, "TLS destructors=") == cpus * 33,
                "worker count or TLS mismatch");
        const auto after = guest.command("stats");
        require(resources(before) == resources(after),
                "resource counts changed\n" + before + after);
        require(field(after, "parallel_peak=") >= 2 &&
                    field(after, "cow_copies=") > field(before, "cow_copies=") &&
                    field(after, "forks=") >= field(before, "forks=") + 35,
                "missing concurrent execution or memory work");
        for (unsigned i = 0; i < cpus; ++i) {
            const auto key = "cpu" + std::to_string(i) + " switches=";
            require(field(after, key) > field(before, key), "no scheduling on " + key);
        }
    }
    const auto state = resources(before);
    require(state[0] == 5 && state[1] == 5 && state[3] == 1 && state[5] == 0,
            "unexpected idle resources\n" + before);
}

void measurements(Guest &guest) {
    for (unsigned n = 0; n < 3; ++n) {
        auto output = guest.expect("bench", "BENCH PASS");
        contains(output, "ipc rtt_tsc n=1024");
        contains(output, "scheduler cpu=0");
        require(field(output, "p50=") <= field(output, "p95=") &&
                    field(output, "p95=") <= field(output, "p99="),
                "unordered percentiles");
        for (const std::string group : {"batch=1 ", "batch=16 "}) {
            contains(output, group);
            const auto line = std::string_view(output).substr(output.find(group));
            require(field(line, "completed=") && field(line, "rpc_per_s="), "empty IPC sample");
        }
        require(field(output, "switches=") && field(output, "tsc_per_switch="),
                "empty scheduler sample");
        std::cout << output;
    }
}

void invalid_images(Guest &guest) {
    for (const auto *file : {"short-elf", "wrong-machine", "libseed.so"})
        guest.expect(file, "error: invalid executable");
    guest.expect("missing-interp", "error: not found");
    const auto reject = [&](const char *name, const char *message) {
        auto output = guest.expect(name, message);
        contains(output, "exit=126");
    };
    reject("missing-lib", "ld-xcore: missing dependency libghost.so");
    reject("missing-symbol", "ld-xcore: undefined symbol no_func");
    reject("bad-relocation", "ld-xcore: invalid relocation");
    guest.expect("dynamic", "DYNAMIC FINI PASS");
    guest.expect("hello after-errors", "Hello, after-errors!");
}

void run(const Config &config) {
    if (config.mode == "loader")
        Fixtures{}.build(config);
    Guest guest(config);
    guest.boot(config.cpus);
    guest.expect("help", "shutdown");
    guest.expect("hello Alice", "Hello, Alice!");
    if (config.mode == "loader") {
        invalid_images(guest);
    } else if (config.mode == "efi") {
        guest.expect("cat /boot/NOTICE", "Z2N Open Source");
        stress(guest, config);
    } else {
        files(guest);
        recovery(guest);
        preempt(guest);
        stress(guest, config);
        measurements(guest);
    }
    guest.shutdown();

    if (config.mode == "volume") {
        fs::copy_file(config.path(".log"), config.path("-first.log"),
                      fs::copy_options::overwrite_existing);
        Guest fresh(config, "-fresh");
        fresh.boot(config.cpus);
        fresh.expect("cat /tmp/reboot", "error: not found");
        fresh.expect("cat /boot/welcome.txt", "Welcome to xCore");
        fresh.shutdown();
    }
}
} // namespace
} // namespace checks

int main(int argc, char **argv) try {
    using namespace checks;
    require(argc >= 7, "run system tests through xmake test");
    std::signal(SIGPIPE, SIG_IGN);
    // Each console operation has its own diagnostic deadline. The outer
    // watchdog also covers process creation and output writes.
    alarm(180);
    Config config{argv[1], argv[2], argv[3], argv[4], argv[5], {"qemu-system-x86_64"}};
    config.qemu.insert(config.qemu.end(), argv + 6, argv + argc);
    std::cout << config.mode << " with " << config.accelerator << " on " << config.cpus
              << " CPUs, serial transcript " << config.path(".serial.txt") << '\n';
    run(config);
    std::cout << "system checks passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << "system check failed: " << error.what() << '\n';
    return 1;
}
