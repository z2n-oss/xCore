#include "fixtures.hpp"
#include "contention.hpp"
#include <array>

namespace checks {
namespace {
using Resources = std::array<uint64_t, 6>;

Resources resources(std::string_view stats) {
    return {field(stats, "processes="), field(stats, "threads="), field(stats, "free_pages="),
            field(stats, "regions="),   field(stats, "handles="), field(stats, "in_flight=")};
}

void files(Guest &guest, const Config &config) {
    guest.expect("cat /boot/welcome.txt", "Welcome to xCore");
    guest.expect("cat /boot/NOTICE", "Z2N Open Source");
    const auto [license, queued] = guest.pipeline("cat /boot/LICENSE", "hello queued");
    require(license == Fixtures{}.text(config, "LICENSE"), "truncated or reordered serial output");
    contains(queued, "Hello, queued!");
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
    guest.quiet("append log -committed");
    guest.expect("svc restart tmpfs", "tmpfs  service  running");
    guest.expect("cat log", "replaced-committed");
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
    contains(tasks, "tmpfs  system  2");
    for (const auto *service : {"serial", "echo", "shell"})
        contains(tasks, std::string(service) + "  system  1");
    guest.expect("cat /tmp/reboot", "temporary");
    guest.expect("run init", "error: permission denied");
    guest.expect("run welcome.txt", "error: invalid executable");
    guest.expect("run missing", "error: not found");
    guest.expect("fault io", "fault vector=13");
    guest.expect("fault page", "fault vector=14");
    guest.expect("fault nx", "fault vector=14");
    guest.expect("fault text", "fault vector=14");
    guest.expect("fault clock", "fault vector=14");
    guest.expect("fault info", "fault vector=14");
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
    contains(guest.expect("vmtest stress", "VM PASS"), "vm ranges=3072");
    const auto tables = guest.expect("vmtest tables", "TABLES PASS pages=512 snapshots=32");
    require(field(tables, "dense_drop=") && field(tables, "sparse_drop=") &&
                field(tables, "share="),
            "missing page table measurements");
    const auto forked = guest.expect("forktest", "FORK PASS");
    contains(forked, "PASS fork runtime locks and TLS cleanup");
    contains(forked, "PASS fork excludes mailbox grants");
    contains(forked, "PASS exit inside callback");
    guest.expect("waittest", "WAITTEST PASS");
    guest.expect("cpustate", "CPUSTATE PASS peers=2 rounds=4 migrations=16 fork=1 blocked=512");
    const auto output = guest.expect("dynamic", "DYNAMIC PASS");
    contains(output, "DYNAMIC FINI PASS");
    contains(output, "DYNAMIC LATE TLS PASS");
}

void stress(Guest &guest, const Config &config) {
    const auto cpus = std::stoul(config.cpus);
    applications(guest);
    guest.expect("smp", "SMP PASS");
    guest.expect("crash serial revoke", "serial lease probe, replacement ready");
    guest.expect("svc status serial", "running  last=fault vector=13");
    guest.expect("forktest limits", "LIMITS PASS threads=138 waves=3 children=1");
    const auto forked = guest.expect("forktest stress", "FORK STRESS PASS cpus=" + config.cpus);
    require(field(forked, "rounds=") == 4 && field(forked, "slots=") == std::max(67ul, cpus),
            "direct child quota");
    contains(guest.expect("retire", "RETIRE PASS cpus=" + config.cpus),
             "rounds=12 joins=12 stops=12 replies=144");
    relay_sample(guest.expect("relays", "RELAYS PASS cpus=" + config.cpus), cpus);
    deadline_sample(guest.expect("deadlines", "DEADLINES PASS cpus=" + config.cpus), cpus);
    dispatch_sample(guest.expect("dispatch", "DISPATCH PASS cpus=" + config.cpus), cpus, false);
    const auto move = guest.expect("dispatch move", "DISPATCH MOVE PASS cpus=" + config.cpus);
    require(field(move, "workers=") == cpus * 2 && field(move, "rounds=") == 32 &&
                field(move, "migrations=") == cpus * 64 && field(move, "unbound=") == cpus * 256,
            "migration and unbound workload");
    const auto initial = guest.command("stats");
    dispatch_sample(guest.expect("vmparallel shoot", "SHOOT PASS cpus=" + config.cpus), cpus, true);
    const auto completed = guest.command("stats");
    const auto batches = field(completed, "tlb_batches=");
    const auto targets = field(completed, "tlb_targets=");
    const auto ipis = field(completed, "tlb_ipis=");
    require(batches > field(initial, "tlb_batches=") && batches <= ipis && ipis <= targets &&
                targets == field(completed, "tlb_acks=") + field(completed, "tlb_departures=") &&
                field(completed, "tlb_full=") > field(initial, "tlb_full="),
            "translation invalidation accounting\n" + initial + completed);
    guest.expect("channels cancel", "CHANNELS CANCEL PASS replied=1 cancelled=15");
    guest.expect("channels stress", "CHANNELS STRESS PASS cpus=" + config.cpus);
    handle_sample(guest.expect("parallel handles", "HANDLES PASS cpus=" + config.cpus), cpus);
    handle_sample(guest.expect("parallel siblings", "SIBLINGS PASS cpus=" + config.cpus), cpus);
    const auto previous = field(guest.command("stats"), "ipc_grants=");
    channel_sample(guest.expect("channels grants", "CHANNELS PASS cpus=" + config.cpus), cpus, true,
                   true);
    auto routing = guest.command("stats");
    require(field(routing, "ipc_grants=") >= previous + cpus * 16,
            "missing cross-CPU IPC grant batches\n" + routing);
    for (bool cross : {false, true}) {
        const auto command = cross ? "channels cross" : "channels";
        channel_sample(guest.expect(command, "CHANNELS PASS cpus=" + config.cpus), cpus, cross);
        auto after = guest.command("stats");
        const auto wakes = cross ? "ipc_remote=" : "ipc_local=";
        // Exclude incidental shell traffic. Every pair must first queue
        // one full batch while its server is away from the mailbox.
        const auto minimum = cpus * 16;
        require(field(after, "ipc_routed=") >= field(routing, "ipc_routed=") + minimum &&
                    field(after, "ipc_queued=") >= field(routing, "ipc_queued=") + minimum &&
                    field(after, wakes) >= field(routing, wakes) + minimum &&
                    field(after, "idle_polls=") >= field(after, "idle_hits="),
                "missing IPC fast path or invalid polling counters\n" + routing + after);
        routing = std::move(after);
    }
    for (bool grants : {false, true}) {
        const auto command = grants ? "channels fanin grants" : "channels fanin";
        channel_sample(guest.expect(command, "FANIN PASS cpus=" + config.cpus), cpus, true, grants,
                       true);
    }
    unchanged_sample(guest.expect("vmparallel unchanged", "UNCHANGED PASS cpus=" + config.cpus));
    target_sample(guest.expect("targets", "TARGETS PASS cpus=" + config.cpus), cpus);
    sparse_sample(guest.expect("sparse", "SPARSE PASS cpus=" + config.cpus), cpus);
    sparse_sample(guest.expect("sparse stride", "STRIDE PASS cpus=" + config.cpus), cpus);
    reclaim_sample(guest.expect("parallel reclaim", "RECLAIM PASS cpus=" + config.cpus), cpus);
    alias_sample(guest.expect("aliases", "ALIASES PASS cpus=" + config.cpus), cpus);
    const auto streams = guest.expect("streams", "STREAMS PASS cpus=" + config.cpus);
    require(field(streams, "batch=") == 16 && field(streams, "echo=") == 32768 &&
                field(streams, "tmpfs=") == 32768 && field(streams, "elapsed_tsc="),
            "independent service streams");
    guest.expect("stats", "cpus=" + config.cpus);
    const auto before = guest.command("stats");
    for (unsigned round = 0; round < 2; ++round) {
        applications(guest);
        contention_sample(guest.expect("contend", "CONTEND PASS cpus=" + config.cpus), cpus);
        const auto parallel = guest.expect("parallel", "PARALLEL PASS cpus=" + config.cpus);
        require(field(parallel, "snapshots=") == cpus * 16 &&
                    field(parallel, "writes=") == cpus * 4096 &&
                    field(parallel, "echoes=") == cpus * 16 && field(parallel, "elapsed_tsc="),
                "parallel workload mismatch");
        if (config.accelerator == "kvm")
            require(field(parallel, "kernel_parallel_peak=") >= 2,
                    "no overlapping kernel snapshot walks");
        const auto shared = guest.expect("vmparallel", "VMPARALLEL PASS cpus=" + config.cpus);
        require(field(shared, "rounds=") == 16 && field(shared, "threads=") == cpus * 4 &&
                    field(shared, "revoke=") == 14,
                "translation revocation mismatch");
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

void syscall_measurements(Guest &guest) {
    const auto text = guest.expect("sysbench", "SYSBENCH PASS");
    for (const std::string name :
         {"timer", "self", "core", "clock", "tls", "set_tls", "affinity", "view_self", "view_core",
          "view_affinity", "view_clock", "enter", "poll", "describe", "stats", "wake",
          "wait_mismatch", "protect", "yield"}) {
        const auto tag = "syscall op=" + name + " cpu=0 n=1024 ";
        contains(text, tag);
        const auto start = text.find(tag);
        auto row = std::string_view(text).substr(start);
        row = row.substr(0, row.find('\n'));
        require(field(row, "p50=") <= field(row, "p95=") &&
                    field(row, "p95=") <= field(row, "p99=") && field(row, "loop_n=") == 4096 &&
                    field(row, "loop_tsc="),
                "invalid syscall measurement for " + name);
    }
    std::cout << text;
}

void measurements(Guest &guest) {
    for (unsigned n = 0; n < 3; ++n) {
        syscall_measurements(guest);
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

void services(Guest &guest) {
    const auto list = guest.expect("svc list", "boot-check  oneshot  failed");
    contains(list, "serial  service  running");
    contains(list, "shell  service  running");
    contains(list, "tmpfs  service  inactive");
    contains(list, "echo  service  inactive");
    contains(list, "sample  periodic  inactive");
    contains(list, "manual96  oneshot  inactive");
    const auto cold = guest.command("stats");
    require(field(cold, "processes=") == 3 && field(cold, "regions=") == 0,
            "unexpected service or backing store on cold boot\n" + cold);
    guest.expect("cat /boot/welcome.txt", "error: service disconnected");
    guest.expect("run /boot/tmpfs", "error: permission denied");
    guest.expect("svc start tmpfs", "tmpfs  service  running");
    guest.expect("cat /boot/welcome.txt", "Welcome to xCore");
    guest.expect("svc start boot-check", "failed  last=exit code=2");
    guest.expect("svc start echo", "echo  service  running");
    guest.expect("svc start boot-check", "complete  last=success");
    guest.expect("svc start manual96", "complete  last=success");
    guest.expect("svc status shell", "runs=1 restarts=0 failures=0 kills=0");
    guest.expect("svc status missing", "error: not found");
    guest.expect("svc stop shell", "error: permission denied");
    guest.expect("svc stop serial", "error: permission denied");
    guest.expect("run /boot/serial", "error: permission denied");
    guest.quiet("write /tmp/note durable-for-one-boot");
    const auto handles = field(guest.command("stats"), "handles=");
    const auto before = guest.command("svc status tmpfs");
    const auto stopped = guest.expect("svc stop tmpfs", "inactive  last=stopped");
    contains(stopped, "kills=0");
    guest.expect("stats", "regions=1 ");
    guest.expect("cat /tmp/note", "error: service disconnected");
    guest.expect("hello independent", "Hello, independent!");
    auto resumed = guest.expect("svc start tmpfs", "tmpfs  service  running");
    require(field(resumed, "pid=") != field(before, "pid="), "same instance after stop and start");
    guest.expect("cat /tmp/note", "durable-for-one-boot");
    guest.expect("svc restart tmpfs", "restarts=2 failures=0 kills=0");
    const auto warm = guest.expect("stats", "regions=1 ");
    require(field(warm, "handles=") == handles, "tmpfs replacement leaked handles");
    guest.expect("svc restart serial", "running  last=stopped");
    for (unsigned i = 0; i < 3; ++i) {
        const auto restart = guest.expect("svc restart shell", "Type 'help' for commands.");
        require(!restart.contains("error:"), "a stop notice overtook the shell's reply");
        const auto shell = guest.expect("svc status shell", "shell  service  running");
        require(field(shell, "runs=") == i + 2 && !field(shell, "kills=") &&
                    !field(shell, "failures="),
                "shell did not restart cleanly");
    }
    guest.expect("svc restart boot-check", "complete  last=success");
    guest.expect("svc start sample", "scheduled  last=success");
    const auto until = Clock::now() + 5s;
    while (field(guest.command("svc status sample"), "runs=") < 3) {
        require(Clock::now() < until, "periodic service did not run");
        poll(nullptr, 0, 80);
    }
    const auto sample = guest.expect("svc stop sample", "periodic  inactive");
    contains(sample, "failures=0 kills=0");
    auto timeout = guest.expect("svc start not-ready", "failed  last=start-timeout");
    contains(timeout, "failures=1 kills=1");
    auto task = guest.expect("svc start blocked-job", "failed  last=run-timeout");
    contains(task, "runs=1 restarts=0 failures=1 kills=1");
    auto failure = guest.expect("svc start storm", "failed  last=fault vector=6");
    contains(failure, "runs=3 restarts=2 failures=3");
    const auto blocked = guest.expect("svc start dependent", "waiting_for=storm");
    contains(blocked, "pid=0 runs=0");
    guest.expect("svc stop dependent", "oneshot  inactive");
    guest.expect("svc start storm", "runs=6 restarts=5 failures=6");
    guest.expect("svc status sample", "runs=" + std::to_string(field(sample, "runs=")) + " ");
    guest.expect("svc status echo", "running  last=none");
    guest.expect("svc status serial", "runs=2 restarts=1 failures=0 kills=0");
    guest.expect("cat /tmp/note", "durable-for-one-boot");
    guest.expect("selftest", "SELFTEST PASS");
    const auto idle = guest.command("stats");
    require(field(idle, "processes=") == 5 && field(idle, "threads=") == 5 &&
                field(idle, "in_flight=") == 0,
            "live process or IPC after service failure");
    guest.expect("bg spin", "started pid=");
}

void foreground(Guest &guest) {
    // First use can populate another demand-backed shell stack page.
    contains(guest.interrupt("spin", "hello queued"), "Hello, queued!");
    guest.expect("ps", "shell  system");
    // Populate the same demand-backed pages, including the job list and
    // kill command, before measuring a second complete transaction.
    const auto transaction = [&] {
        const auto before = guest.command("stats");
        const auto background = field(guest.command("bg spin"), "started pid=");
        contains(guest.interrupt("run spin ready", "hello later", "spin ready to interrupt"),
                 "Hello, later!");
        const auto tasks = guest.command("ps");
        contains(tasks, std::to_string(background) + "  spin  app");
        require(field(guest.command("stats"), "processes=") == field(before, "processes=") + 1,
                "foreground process survived interrupt");
        guest.quiet("kill " + std::to_string(background));
        const auto [first, second] = guest.pipeline("hello first", "hello next");
        contains(first, "Hello, first!");
        contains(second, "Hello, next!");
        return guest.command("stats");
    };
    const auto before = transaction();
    const auto after = transaction();
    require(resources(before) == resources(after), "foreground resource change\n" + before + after);
    guest.expect("crash shell", "Type 'help' for commands.");
    contains(guest.interrupt("spin", "hello new-shell"), "Hello, new-shell!");
}

void invalid_images(Guest &guest) {
    guest.expect("cat /boot/welcome.txt", "Welcome to xCore");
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

void high_memory(Guest &guest, const Config &config) {
    constexpr uint64_t low_limit = uint64_t{1} << 32;
    constexpr std::string_view marker = " kernel root=0x";
    std::ifstream log(config.path(".log"));
    uint64_t root{};
    for (std::string line; std::getline(log, line);) {
        const auto index = line.find(marker);
        if (index == std::string::npos)
            continue;
        const auto *start = line.data() + index + marker.size();
        const auto *end = line.data() + line.size();
        const auto [next, error] = std::from_chars(start, end, root, 16);
        require(error == std::errc{} && next == end, "invalid supervisor root");
        break;
    }
    require(root >= low_limit, "supervisor root did not exercise high physical memory");
    require(field(guest.command("stats"), "free_pages=") > low_limit / 4096,
            "less than 4 GiB available in a 5 GiB guest");
    guest.expect("vmtest frames", "FRAMES PASS");
    guest.expect("vmtest stress", "VM PASS");
    guest.expect("forktest", "FORK PASS");
}

void run(const Config &config) {
    if (config.mode == "loader" || config.mode == "services")
        Fixtures{}.build(config);
    Guest guest(config);
    if (config.mode == "services")
        guest.boot(config.cpus, "failed  last=exit code=1");
    else
        guest.boot(config.cpus);
    guest.expect("help", "shutdown");
    guest.expect("hello Alice", "Hello, Alice!");
    if (config.mode == "ram") {
        high_memory(guest, config);
    } else if (config.mode == "loader") {
        invalid_images(guest);
    } else if (config.mode == "services") {
        services(guest);
    } else if (config.mode == "topology" || config.mode == "wide") {
        const auto count = std::stoul(config.cpus);
        const auto output = guest.expect("smp affinity", "AFFINITY PASS cpus=" + config.cpus);
        require(field(output, " words=") == (count + 63) / 64 &&
                    field(output, " bit63=") == (count >= 64) &&
                    field(output, " cross_word=") == (count > 64),
                "missing affinity coverage");
        if (config.mode == "topology")
            guest.expect("dispatch move", "DISPATCH MOVE PASS cpus=" + config.cpus);
        require(field(guest.command("stats"), "cpu" + std::to_string(count - 1) + " switches="),
                "last CPU was never scheduled");
    } else if (config.mode == "population") {
        const auto before = guest.command("stats");
        const auto output = guest.expect("population", "POPULATION PASS");
        contains(output, "children=40 clients=80 local=24 waves=3 transfers=240");
        const auto idle = guest.command("stats");
        for (auto metric : {"processes=", "threads=", "regions=", "handles=", "in_flight="})
            require(field(idle, metric) == field(before, metric),
                    std::string("population leaked ") + metric);
    } else if (config.mode == "requests") {
        contains(guest.expect("selftest", "SELFTEST PASS"), "PASS cancellation");
        guest.expect("channels cancel", "CHANNELS CANCEL PASS replied=1 cancelled=15");
        foreground(guest);
    } else if (config.mode == "efi" || config.mode == "smp") {
        guest.expect("cat /boot/NOTICE", "Z2N Open Source");
        stress(guest, config);
    } else {
        files(guest, config);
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
    auto machine = reserve_machine(config);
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
