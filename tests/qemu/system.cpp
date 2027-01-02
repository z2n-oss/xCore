#include "fixtures.hpp"
#include "root.hpp"
#include "contention.hpp"
#include <array>
#include <xc/log.hpp>

namespace checks {
namespace {
using Resources = std::array<uint64_t, 6>;

Resources resources(std::string_view stats) {
    return {field(stats, "processes="), field(stats, "threads="), field(stats, "free_pages="),
            field(stats, "regions="),   field(stats, "handles="), field(stats, "in_flight=")};
}

// Init holds the manager checkpoint, tmpfs backing and civil clock.
constexpr unsigned persistent_regions = 3;

void idle_resources(Guest &guest, const std::string &stats) {
    const auto tasks = guest.command("ps");
    const auto system_tasks = std::ranges::count(tasks, '\n') - 1;
    const auto state = resources(stats);
    require(system_tasks > 0 && !tasks.contains("  app  ") &&
                state[0] == static_cast<uint64_t>(system_tasks) && state[1] == state[0] &&
                state[3] == persistent_regions && !state[5],
            "unexpected idle resources\n" + stats + tasks);
}

void files(Guest &guest, const Config &config) {
    guest.quiet("true");
    guest.expect("run /boot/false", "exit=1");
    require(guest.command("echo -n \"two  words\" tail") == "two  words tail",
            "quoted echo lost an argument or added a newline");
    guest.expect("echo \"unfinished", "error: invalid argument");
    guest.expect("ls \"/tmp\"junk", "error: invalid argument");
    guest.expect("run /boot/echo profile", "profile\n");
    const auto long_line = std::string(256, 'x');
    require(guest.command("echo " + long_line) == long_line + "\n", "truncated mapped launch");
    guest.expect("id", "no active session");
    guest.expect("cat /boot/welcome.txt", "Welcome to xCore");
    guest.expect("cat /boot/NOTICE", "Z2N Open Source");
    guest.quiet("write \"/tmp/old copy\" short");
    guest.quiet("cp /boot/LICENSE \"/tmp/old copy\"");
    const auto [license, queued] = guest.pipeline("cat \"/tmp/old copy\"", "hello queued");
    require(license == Fixtures{}.text(config, "LICENSE"), "truncated or reordered serial output");
    contains(queued, "Hello, queued!");
    guest.quiet("touch /tmp/empty");
    guest.quiet("cat /tmp/empty");
    guest.quiet("cp /tmp/empty \"/tmp/old copy\"");
    guest.expect("stat \"/tmp/old copy\"", "size=0");
    guest.quiet("rm /tmp/empty");
    guest.quiet("rm \"/tmp/old copy\"");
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
    guest.expect("write log", "usage: write FILE TEXT\nexit=2");
    guest.expect("append log", "usage: append FILE TEXT\nexit=2");
    require(guest.command("cat log") == "first\n", "incomplete edit changed file contents");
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

uint64_t manager_id(const std::string &tasks) {
    const auto entry = tasks.find("  manager  system ");
    require(entry != tasks.npos, "missing manager in task list\n" + tasks);
    const auto start = tasks.rfind('\n', entry);
    return field(std::string_view(tasks).substr(start + 1), "");
}

void replace_manager(Guest &guest) {
    const auto before = manager_id(guest.command("ps"));
    guest.expect("crash manager", "manager disconnected, replacement ready");
    require(manager_id(guest.command("ps")) != before, "stale manager generation");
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
    const auto spin = field(guest.command("bg spin"), "started pid=");
    const auto serial = guest.command("svc status serial");
    const auto tmpfs = guest.command("svc status tmpfs");
    const auto shell = guest.command("svc status shell");
    guest.expect("svc stop echo", "inactive  last=stopped");
    replace_manager(guest);
    require(serial == guest.command("svc status serial") &&
                tmpfs == guest.command("svc status tmpfs") &&
                shell == guest.command("svc status shell"),
            "healthy service changed during takeover");
    guest.expect("svc status echo", "inactive  last=stopped");
    guest.expect("cat /tmp/reboot", "temporary");
    guest.expect("ps", std::to_string(spin) + "  spin  app");
    guest.expect("kill 9223372036854775807", "error: not found");
    for (const auto *bad : {"9223372036854775808", "18446744073709551616", "-1", "", "7x"})
        guest.expect(std::string("kill ") + bad, "error: invalid argument");
    guest.quiet("kill " + std::to_string(spin));
    guest.expect("svc start echo", "service  running");
    guest.expect("run init", "error: permission denied");
    guest.expect("run /boot/echod", "error: permission denied");
    guest.expect("run /boot/manager", "error: permission denied");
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
    table_sample(guest.expect("vmtest tables", "TABLES PASS"));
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

void migration(Guest &guest) {
    const auto cpus = guest.cpus();
    const auto move = guest.sample("dispatch move", "DISPATCH MOVE");
    require(field(move, "workers=") == cpus * 2 && field(move, "rounds=") == 32 &&
                field(move, "migrations=") == cpus * 64 && field(move, "unbound=") == cpus * 256,
            "migration and unbound workload");
}

void stress(Guest &guest) {
    const auto cpus = guest.cpus();
    guest.expect("crash serial revoke", "serial lease probe, replacement ready");
    guest.expect("svc status serial", "running  last=fault vector=13");
    guest.expect("forktest limits", "LIMITS PASS threads=138 waves=3 children=1");
    auto families = [&] {
        const auto forked = guest.sample("forktest stress", "FORK STRESS");
        require(field(forked, "rounds=") == 4 && field(forked, "slots=") == std::max(67ul, cpus),
                "direct child quota");
    };
    families(); // Warm process storage past the old capacity.

    relay_sample(guest.sample("relays", "RELAYS"), cpus);
    deadline_sample(guest.sample("deadlines", "DEADLINES"), cpus);
    fine_sample(guest.sample("deadlines fine", "FINE"), cpus);
    const auto started = Clock::now();
    const auto sample = guest.sample("deadlines idle", "TIMERS");
    const auto wall = Clock::now() - started;
    timer_sample(sample);
    require(wall >= std::chrono::milliseconds(field(sample, "delay_ms=")),
            "sleep ended early on the host clock");
    dispatch_sample(guest.sample("dispatch", "DISPATCH"), cpus, false);
    migration(guest);
    const auto initial = guest.command("stats");
    dispatch_sample(guest.sample("vmparallel shoot", "SHOOT"), cpus, true);
    const auto completed = guest.command("stats");
    const auto delta = [&](std::string_view key) {
        const auto start = field(initial, key), end = field(completed, key);
        require(start <= end, "counter decreased " + std::string(key));
        return end - start;
    };
    const auto batches = delta("tlb_batches=");
    const auto targets = delta("tlb_targets=");
    const auto ipis = delta("tlb_ipis=");
    require(batches && batches <= ipis && ipis <= targets &&
                targets == delta("tlb_acks=") + delta("tlb_departures=") && delta("tlb_full="),
            "translation invalidation accounting\n" + initial + completed);
    guest.expect("channels cancel", "CHANNELS CANCEL PASS replied=1 cancelled=15");
    handle_sample(guest.sample("parallel handles", "HANDLES"), cpus);
    handle_sample(guest.sample("parallel siblings", "SIBLINGS"), cpus);
    const auto previous = field(guest.command("stats"), "ipc_grants=");
    channel_sample(guest.sample("channels grants", "CHANNELS"), cpus, true, true);
    auto routing = guest.command("stats");
    require(field(routing, "ipc_grants=") >= previous + cpus * 16,
            "missing cross-CPU IPC grant batches\n" + routing);
    for (bool cross : {false, true}) {
        const auto command = cross ? "channels cross" : "channels";
        channel_sample(guest.sample(command, "CHANNELS"), cpus, cross);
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
        channel_sample(guest.sample(command, "FANIN"), cpus, true, grants, true);
    }
    unchanged_sample(guest.sample("vmparallel unchanged", "UNCHANGED"));
    target_sample(guest.sample("targets", "TARGETS"), cpus);
    sparse_sample(guest.sample("sparse", "SPARSE"), cpus);
    sparse_sample(guest.sample("sparse stride", "STRIDE"), cpus);
    reclaim_sample(guest.sample("parallel reclaim", "RECLAIM"), cpus);
    alias_sample(guest.sample("aliases", "ALIASES"), cpus);
    stream_sample(guest.sample("streams", "STREAMS"));
    auto before = guest.command("stats");
    require(field(before, "cpus=") == cpus, "incorrect CPU count in stats");
    for (unsigned round = 0; round < 2; ++round) {
        // Compare at the same foreground boundary after the manager has
        // observed every child exit from these workloads.
        families();
        check_retirement(guest);
        heap_sample(guest.sample("heapbench remote", "HEAP"), cpus);
        drain_sample(guest.sample("asyncbench drain", "DRAIN"));
        async_sample("async_scopemix", guest.sample("asyncbench scopemix", "ASYNC"), cpus);
        guest.sample("channels stress", "CHANNELS STRESS");
        applications(guest);
        contention_sample(guest.sample("contend", "CONTEND"), cpus);
        parallel_sample(guest.sample("parallel", "PARALLEL"), cpus);
        check_revocation(guest);
        auto output = guest.sample("smp stress", "SMP");
        require(field(output, "rounds=") == 32 && field(output, "increments=") == cpus * 32 * 256 &&
                    field(output, "TLS destructors=") == cpus * 33,
                "worker count or TLS mismatch");
        auto after = guest.command("stats");
        require(resources(before) == resources(after),
                "resource counts changed\n" + before + after);
        require(field(after, "cow_copies=") > field(before, "cow_copies=") &&
                    field(after, "forks=") > field(before, "forks="),
                "missing concurrent execution or memory work");
        for (unsigned i = 0; i < cpus; ++i) {
            const auto key = "cpu" + std::to_string(i) + " switches=";
            require(field(after, key) > field(before, key), "no scheduling on " + key);
        }
        before = std::move(after);
    }
    idle_resources(guest, before);
}

void syscall_measurements(Guest &guest) {
    const auto text = guest.expect("sysbench", "SYSBENCH PASS");
    for (const std::string name :
         {"timer", "self", "core", "clock", "tls", "set_tls", "affinity", "view_self", "view_core",
          "view_affinity", "view_clock", "enter", "poll", "describe", "stats", "wake",
          "wait_mismatch", "protect", "yield"}) {
        const auto tag = "syscall op=" + name + " cpu=0 n=1024 ";
        const auto row = output_row(text, tag);
        require(field(row, "p50=") <= field(row, "p95=") &&
                    field(row, "p95=") <= field(row, "p99=") && field(row, "loop_n=") == 4096 &&
                    field(row, "loop_tsc="),
                "invalid syscall measurement for " + name);
    }
    std::cout << text;
}

void measurements(Guest &guest) {
    syscall_measurements(guest);
    auto output = guest.expect("bench", "BENCH PASS");
    const auto rtt = output_row(output, "ipc rtt_tsc n=1024 ");
    require(field(rtt, "p50=") && field(rtt, "p50=") <= field(rtt, "p95=") &&
                field(rtt, "p95=") <= field(rtt, "p99="),
            "unordered percentiles");
    for (const auto batch : {1, 16}) {
        const auto row = output_row(output, "ipc batch=" + std::to_string(batch) + " ");
        const auto count = field(row, "completed="), elapsed = field(row, "guest_ms=");
        require(count && count % batch == 0 && elapsed &&
                    field(row, "rpc_per_s=") == count * 1000 / elapsed,
                "invalid IPC sample");
    }
    const auto scheduler = output_row(output, "scheduler cpu=0 ");
    require(field(scheduler, "switches=") && field(scheduler, "tsc_per_switch="),
            "empty scheduler sample");
    std::cout << output;
}

std::string retired_files(Guest &guest) {
    // A new request observes any earlier final-release notification.
    guest.expect("cat /boot/NOTICE", "Z2N Open Source");
    return guest.command("stats");
}

void descriptors(Guest &guest) {
    relative_metadata(guest);
    const auto cycle = [&] {
        guest.expect("fdtest", "exit=44");
        guest.expect("fdtest fault", "fault vector=6");
        return retired_files(guest);
    };
    const auto warm = cycle();
    const auto after = cycle();
    require(resources(warm) == resources(after), "descriptor leak after death\n" + warm + after);
    guest.quiet("write /tmp/progress start");
    guest.quiet("write /tmp/phase A");
    const auto client = field(guest.command("bg fdtest recover"), "started pid=");
    progress(guest, "ready");
    guest.expect("crash manager", "manager disconnected, replacement ready");
    guest.expect("ps", std::to_string(client) + "  fdtest  app");
    guest.expect("crash tmpfs", "tmpfs disconnected, replacement ready");
    guest.quiet("write /tmp/phase B");
    progress(guest, "passed");
    guest.quiet("rm /tmp/progress");
    guest.quiet("rm /tmp/phase");
    guest.expect("svc stop tmpfs", "inactive  last=stopped");
    guest.expect("fdtest offline", "exit=45");
    guest.expect("svc start tmpfs", "tmpfs  service  running");
}

void sparse_files(Guest &guest) {
    guest.expect("tmpcheck fill", "TMPFS FILL PASS");
    guest.expect("crash tmpfs", "tmpfs disconnected, replacement ready");
    guest.expect("tmpcheck drain", "TMPFS DRAIN PASS");
    const auto before = retired_files(guest);
    guest.expect("tmpcheck cycle", "TMPFS CYCLE PASS");
    const auto after = retired_files(guest);
    require(resources(before) == resources(after),
            "sparse storage or lease survived final close\n" + before + after);
}

void civil_clock(Guest &guest) {
    guest.expect("svc start rtc", "rtc  service  running");
    const auto sampled = field(guest.command("clock"), "unix=");
    guest.expect("run rtc", "error: permission denied");
    guest.expect("clock set 9223372037", "error: invalid argument");
    guest.expect("clock set 4102444800", "2100-01-01T00:00:");
    const auto before = field(guest.command("stats"), "uptime_ms=");
    guest.expect("clock set 951782400", "2000-02-29T00:00:");
    guest.expect("crash rtc", "rtc disconnected, replacement ready");
    guest.expect("clock", "2000-02-29T00:00:");
    guest.expect("crash manager", "manager disconnected, replacement ready");
    guest.expect("clock", "2000-02-29T00:00:");
    const auto fresh = field(guest.command("clock sync"), "unix=");
    const auto after = field(guest.command("stats"), "uptime_ms=");
    require(after >= before && fresh >= sampled && fresh - sampled <= (after - before) / 1000 + 2,
            "RTC resampling or monotonic timeline changed unexpectedly");
    guest.expect("svc stop rtc", "inactive  last=stopped");
    guest.expect("clock sync", "error: service disconnected");
    contains(guest.command("clock"), "unix=");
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
    require(field(cold, "processes=") == 4 && field(cold, "regions=") == persistent_regions,
            "unexpected cold processes, checkpoint or sparse backing\n" + cold);
    guest.expect("clock", "error: service unavailable");
    civil_clock(guest);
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
    require(field(guest.command("stats"), "regions=") == field(cold, "regions="),
            "stopping tmpfs lost its backing or left another object");
    guest.expect("cat /tmp/note", "error: service disconnected");
    guest.expect("hello independent", "Hello, independent!");
    auto resumed = guest.expect("svc start tmpfs", "tmpfs  service  running");
    require(field(resumed, "pid=") != field(before, "pid="), "same instance after stop and start");
    guest.expect("cat /tmp/note", "durable-for-one-boot");
    guest.expect("svc restart tmpfs", "restarts=2 failures=0 kills=0");
    const auto warm = guest.command("stats");
    require(field(warm, "regions=") == field(cold, "regions="), "extra replacement backing");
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
    replace_manager(guest);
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
    replace_manager(guest);
    guest.expect("svc status storm", "runs=3 restarts=2 failures=3");
    const auto blocked = guest.expect("svc start dependent", "waiting_for=storm");
    contains(blocked, "pid=0 runs=0");
    guest.expect("svc stop dependent", "oneshot  inactive");
    guest.expect("svc start storm", "runs=6 restarts=5 failures=6");
    guest.expect("svc status sample", "runs=" + std::to_string(field(sample, "runs=")) + " ");
    guest.expect("svc status echo", "running  last=none");
    guest.expect("svc status serial", "runs=2 restarts=1 failures=0 kills=0");
    guest.expect("cat /tmp/note", "durable-for-one-boot");
    guest.expect("selftest", "SELFTEST PASS");
    idle_resources(guest, guest.command("stats"));
    guest.expect("bg spin", "started pid=");
}

void foreground(Guest &guest) {
    guest.expect("fg", "no interrupted job");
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

void mixed(Guest &guest) {
    const auto cycle = [&](bool inject) {
        guest.quiet("write /tmp/progress waiting");
        guest.quiet("write /tmp/phase A");
        const auto before = guest.command("stats");
        const auto spin = std::to_string(field(guest.command("bg spin"), "started pid="));
        const auto client = std::to_string(field(guest.command("bg mixed"), "started pid="));
        progress(guest, "A\n");
        if (inject)
            replace_manager(guest);
        const auto tasks = guest.command("ps");
        contains(tasks, spin + "  spin  app");
        contains(tasks, client + "  mixed  app");
        guest.expect("hello mixed", "Hello, mixed!");
        if (inject) {
            guest.expect("svc stop echo", "inactive");
            progress(guest, "X\n");
            guest.expect("svc start echo", "running");
        }
        guest.quiet("write /tmp/phase B");
        progress(guest, "B\n");
        guest.expect("fault page", "fault vector=14");
        if (inject)
            guest.expect("crash tmpfs", "tmpfs disconnected, replacement ready");
        guest.expect("cat /tmp/phase", "B");
        guest.quiet("write /tmp/phase C");
        progress(guest, "C\n");
        guest.expect("dynamic", "DYNAMIC LATE TLS PASS");
        guest.quiet("write /tmp/phase Q");
        const auto report = progress(guest, "done ");
        const auto grants = field(report, "grants=");
        const auto rounds = field(report, "n=");
        require(grants >= 4 && (inject ? grants < rounds : grants == rounds) &&
                    field(report, "p50=") <= field(report, "p99=") &&
                    field(report, "p99=") <= field(report, "max="),
                "invalid mixed sample");
        guest.quiet("kill " + spin);
        const auto limit = Clock::now() + 5s;
        for (;;) {
            auto after = guest.command("stats");
            if (field(after, "processes=") == field(before, "processes=")) {
                require(field(after, "preemptions=") > field(before, "preemptions=") &&
                            field(after, "cow_copies=") >= field(before, "cow_copies=") + rounds,
                        "missing preemption or COW copy");
                for (auto key : {"threads=", "regions=", "handles=", "in_flight="})
                    require(field(after, key) == field(before, key),
                            std::string("retained resource ") + key);
                require(!field(after, "in_flight="), "outstanding requests after recovery");
                return after;
            }
            require(Clock::now() < limit, "background process survived\n" + after);
        }
    };
    // Replacement can change which per-CPU slabs hold the running services.
    // Repeat against the same owners for an exact free-page comparison.
    const auto warm = cycle(true);
    const auto final = cycle(false);
    require(resources(warm) == resources(final), "mixed resource drift\n" + warm + final);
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
    if constexpr (xc::log_enabled(xc::LogLevel::Info)) {
        std::ifstream log(config.path(".log"));
        const std::string contents(std::istreambuf_iterator<char>{log}, {});
        require(logged_hex(contents, " kernel root=0x") >= low_limit,
                "supervisor root did not exercise high physical memory");
    }
    require(field(guest.command("stats"), "free_pages=") > low_limit / 4096,
            "less than 4 GiB available in a 5 GiB guest");
    guest.expect("vmtest frames", "FRAMES PASS");
    guest.expect("vmtest stress", "VM PASS");
    guest.expect("forktest", "FORK PASS");
}

void run(const Config &config) {
    if (config.mode == "root" || config.mode == "identity" || config.mode == "rootio") {
        Fixtures{}.build(config);
        if (config.mode == "rootio")
            root_io(config);
        else if (config.mode == "identity")
            interrupted_accounts(config);
        else
            root_volume(config);
        return;
    }
    if (config.mode == "block" || config.mode == "storage") {
        Fixtures{}.build(config);
        const auto formatter =
            config.firmware_config.parent_path().parent_path() / "scripts/mkdata.py";
        storage(config, formatter);
        return;
    }
    if (config.mode == "construction") {
        Fixtures{}.build(config);
        Child machine;
        machine.start(config.qemu);
        require(machine.exited(25s), "alternate root did not complete");
        std::ifstream log(config.path(".log"));
        const std::string contents(std::istreambuf_iterator<char>{log}, {});
        contains(contents, "construction complete");
        require(contents.contains("xCore: shutdown") == xc::log_enabled(xc::LogLevel::Info) &&
                    contents.contains("xCore: XCBP accepted") ==
                        xc::log_enabled(xc::LogLevel::Debug) &&
                    contents.contains("xCore: initial task ready") ==
                        xc::log_enabled(xc::LogLevel::Verbose),
                "unexpected kernel log levels");
        return;
    }
    if (config.mode == "loader" || config.mode == "services" || config.mode == "adoption" ||
        config.mode == "mixed" || config.mode == "libc")
        Fixtures{}.build(config);
    Guest guest(config);
    if (config.mode == "services")
        guest.boot("failed  last=exit code=1");
    else
        guest.boot();
    if (config.mode == "libc") {
        guest.expect("svc start rtc", "rtc  service  running");
        guest.expect("cmain alpha  beta", "exit=42");
        guest.expect("cppmain", "exit=43");
        guest.expect("calendar", "exit=47");
        guest.expect("convert", "exit=46");
        guest.expect("environment", "exit=50");
        guest.expect("locale", "exit=48");
        guest.expect("jump", "exit=49");
        guest.expect("stdio", "STDIO PASS");
        guest.expect("threads", "exit=44");
        guest.expect("threads last", "exit=46");
        guest.quiet("threads solo");
#ifdef XCORE_LLVM_RUNTIMES
        guest.expect("floats", "exit=60");
        guest.expect("exceptions", "exit=57");
        guest.expect("cross", "exit=58");
        guest.expect("threaded", "exit=45");
        guest.expect("hosted", "exit=59");
#endif
        guest.expect("ownercheck", "exit=46");
        guest.expect("idtest", "exit=61");
        descriptors(guest);
    } else if (config.mode == "mixed") {
        mixed(guest);
        sparse_files(guest);
    } else if (config.mode == "ram") {
        high_memory(guest, config);
    } else if (config.mode == "loader") {
        invalid_images(guest);
    } else if (config.mode == "adoption") {
        contains(guest.interrupt("spin ready", "hello attached", "ADOPTION recovered"),
                 "Hello, attached!");
        require(!guest.command("ps").contains("spin  app"), "foreground process survived ETX");
    } else if (config.mode == "services") {
        services(guest);
    } else if (config.mode == "topology" || config.mode == "wide") {
        const auto count = guest.cpus();
        const auto output = guest.sample("smp affinity", "AFFINITY");
        require(field(output, "words=") == (count + 63) / 64 &&
                    field(output, "bit63=") == (count >= 64) &&
                    field(output, "cross_word=") == (count > 64),
                "missing affinity coverage");
        if (config.mode == "topology")
            migration(guest);
        require(field(guest.command("stats"), "cpu" + std::to_string(count - 1) + " switches="),
                "last CPU was never scheduled");
    } else if (config.mode == "population") {
        // The supervisor observes all child exits before completing the
        // foreground job. A parent wait alone can leave unreaped records.
        const auto warm = resources(check_population(guest));
        require(resources(check_population(guest)) == warm, "population resource drift");
    } else if (config.mode == "requests") {
        contains(guest.expect("selftest", "SELFTEST PASS"), "PASS cancellation");
        guest.expect("channels cancel", "CHANNELS CANCEL PASS replied=1 cancelled=15");
        foreground(guest);
    } else if (config.mode == "efi" || config.mode == "smp") {
        guest.expect("cat /boot/NOTICE", "Z2N Open Source");
        stress(guest);
    } else {
        guest.expect("help", "shutdown");
        // End the first terminal message exactly after the argument.
        const std::string argument(xc::abi::max_text - std::string_view("Hello, ").size(), 'a');
        guest.expect("hello " + argument, "Hello, " + argument + "!  pid=");
        files(guest, config);
        recovery(guest);
        preempt(guest);
        stress(guest);
        measurements(guest);
    }
    guest.shutdown();

    if (config.mode == "volume") {
        fs::copy_file(config.path(".log"), config.path("-first.log"),
                      fs::copy_options::overwrite_existing);
        Guest fresh(config, "-fresh");
        fresh.boot();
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
