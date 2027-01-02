#include "foreground.hpp"
#include "accounts.hpp"
#include "client/console.hpp"
#include "client/command.hpp"
#include "client/command_line.hpp"
#include "client/lifecycle.hpp"
#include "client/files.hpp"
#include "client/civil_time.hpp"
#include <xc/calendar.hpp>
#include "client/manager.hpp"
#include "protocol/fault.hpp"
#include <charconv>

namespace {
using namespace services;
constexpr char prompt[] = "xcore> ";

class Shell {
    char cwd_[fs::max_path] = "/";
    char input_[fs::max_path]{};
    usize used_{};
    bool previous_cr_{};
    bool overflow_{};
    bool quitting_{};
    bool detached_{};
    JobId last_job_{};
    shell::Session session_;

    void umask(char *args) {
        if (!*args) {
            println("{:04o}", file_creation_mask());
            return;
        }
        const auto requested = cli::mode(word(args), 0777);
        if (!requested || *args)
            return report(Status::invalid);
        set_file_creation_mask(*requested);
    }

    void cd(char *args) {
        const auto name = cli::next_word(args);
        if (!name || *args)
            return report(Status::invalid);
        report(fs::enter(*name, cwd_));
    }

    static void tasks() {
        line("PID  NAME  KIND  RESTARTS");
        u64 cursor = 0;
        for (;;) {
            auto entry = manager::task(cursor);
            if (!entry) {
                report(entry.error());
                return;
            }
            if (!entry->next())
                return;
            println("{}  {}  {}  {}", entry->pid(), entry->name(),
                    entry->application() ? "app" : "system", entry->restarts());
            cursor = entry->next();
        }
    }

    // Before login only diagnostics of the unassigned subject are
    // available. The file owners enforce the public archive boundary.
    static bool recovery_tool(const char *line) {
        if (xc::detail::bounded_length(line, 6) == 6 && !memcmp(line, "/boot/", 6))
            line += 6;
        constexpr const char *tools[]{"ls", "cat", "stat", "pwd", "df", "id"};
        for (const auto *tool : tools) {
            auto *end = line;
            while (*tool && *tool == *end) {
                ++tool;
                ++end;
            }
            if (!*tool && (!*end || cli::space(*end)))
                return true;
        }
        return false;
    }

    void run(const char *command, bool background) {
        if (!session_.active() && (background || !recovery_tool(command)))
            return report(Status::denied);
        Message m;
        auto grant = encode_command(m, command, cwd_);
        if (!grant)
            return report(grant.error());
        if (background) {
            m.args[0] = 1;
            const auto response = request({service(Slot::manager), abi::Consent::launch}, m,
                                          grant->get(), Rights::read);
            if (response.status == Status::ok)
                println("started pid={}", response.message.args[0]);
            else
                report(manager::outcome(response.status));
            return;
        }
        if (detached_)
            return line("use fg to recover the previous job");
        if (last_job_.value == ~u64{})
            return report(Status::limit);
        ++last_job_.value;
        observe(m, grant->get());
    }

    void observe(Message &m, Handle memory = {}) {
        m.args[1] = last_job_.value;
        EventLoop loop;
        auto job =
            shell::foreground(loop, service(Slot::manager), service(Slot::terminal), m, memory);
        if (!job && job.error() == Status::cancelled) {
            quitting_ = true;
            return;
        }
        detached_ = !job || job->status == Status::interrupted;
        if (detached_) {
            if (!job)
                report(manager::outcome(job.error()));
            println("job {} interrupted, use fg to reattach", last_job_.value);
            return;
        }
        if (job->status == Status::fault) {
            Diagnostic text;
            format_to(text, "fault vector={} rip={:#x}", job->vector, job->ip);
            if (job->vector == 14)
                text.append(" address=").hex(job->address);
            println(text);
        } else if (job->status != Status::ok) {
            report(job->status);
        } else if (job->stop != shell::Stop::none && job->code == forced_exit) {
            line(job->stop == shell::Stop::interrupt ? "^C" : "terminal lost, job stopped");
        } else if (job->code) {
            println("exit={}", job->code);
        }
    }

    void services_command(char *args) {
        auto *action = word(args);
        const auto *name = word(args);
        ManagerOp op{};
        if (!*action || equal(action, "list") || equal(action, "status"))
            op = ManagerOp::unit_status;
        else if (equal(action, "start"))
            op = ManagerOp::unit_start;
        else if (equal(action, "stop"))
            op = ManagerOp::unit_stop;
        else if (equal(action, "restart"))
            op = ManagerOp::unit_restart;
        else {
            line("usage: svc [list|status [NAME]|start NAME|stop NAME|restart NAME]");
            return;
        }
        if (op != ManagerOp::unit_status && !session_.administrator()) {
            // Recovery may bring up a missing prerequisite but cannot
            // stop or replace a healthy service.
            if (op != ManagerOp::unit_start ||
                !(equal(name, "block") || equal(name, "ext2") || equal(name, "identity") ||
                  equal(name, "tmpfs") || equal(name, "rtc")))
                return report(Status::denied);
        }
        if (*args || (op != ManagerOp::unit_status && !*name)) {
            report(Status::invalid);
            return;
        }
        u32 cursor = 0;
        for (;;) {
            auto result = manager::unit(op, name, cursor);
            if (!result) {
                report(result.error());
                return;
            }
            if (op == ManagerOp::unit_restart && equal(name, "shell")) {
                quitting_ = true;
                return;
            }
            const auto &r = *result;
            if (!*r.summary())
                return;
            println("{} pid={} runs={} restarts={} failures={} kills={}", r.summary(), r.pid(),
                    r.runs(), r.restarts(), r.failures(), r.kills());
            if (*name)
                return;
            cursor = r.next();
        }
    }

    static void crash(const char *name) {
        if (equal(name, "shell"))
            __builtin_trap();
        if (equal(name, "manager")) {
            const auto event = request(service(Slot::manager), message(FaultOp::crash));
            if (event.status != Status::peer_closed) {
                report(event.status);
                return;
            }
            Reconnect reconnect;
            do {
                if (manager::task(0)) {
                    line("manager disconnected, replacement ready");
                    return;
                }
            } while (reconnect.pause());
            report(Status::interrupted);
            return;
        }
        const bool revoke = equal(name, "serial revoke");
        if (revoke)
            name = "serial";
        if (equal(name, "fs"))
            name = "tmpfs";
        const auto *entry = binding(units::profile(name));
        if (!entry) {
            line("usage: crash manager|tmpfs|serial [revoke]|echo|rtc|block|ext2|identity|shell");
            return;
        }
        auto old = manager::unit(ManagerOp::unit_status, name);
        if (!old || !old->pid()) {
            report(Status::peer_closed);
            return;
        }
        if (!service(entry->port)) {
            // A controller may terminate this incarnation, but it has no
            // authority to issue block requests on the private endpoint.
            const auto stopped = manager::unit(ManagerOp::unit_terminate, name, old->pid());
            if (!stopped)
                return report(stopped.error());
        } else {
            auto event = request(service(entry->port),
                                 message(revoke ? FaultOp::revoke_io : FaultOp::crash));
            if (event.status != (revoke ? Status::ok : Status::peer_closed))
                return report(event.status);
        }
        auto ready = manager::unit(ManagerOp::wait_ready, name, old->pid());
        if (ready) {
            println("{} {}, replacement ready", name, revoke ? "lease probe" : "disconnected");
        } else
            report(ready.error());
    }

    static void civil_time(char *args) {
        auto *action = word(args);
        Status status = Status::ok;
        if (equal(action, "sync") && !*args) {
            status = civil::adjust(civil::Op::synchronize);
        } else if (equal(action, "set")) {
            u64 seconds;
            const auto *end = args + length(args);
            const auto [next, error] = std::from_chars(args, end, seconds);
            if (error != std::errc{} || next != end || seconds > INT64_MAX / calendar::nanoseconds)
                return report(Status::invalid);
            status = civil::adjust(civil::Op::set, seconds * calendar::nanoseconds);
        } else if (*action)
            return line("usage: clock [sync|set UNIX_SECONDS]");
        if (status != Status::ok)
            return report(status);
        const auto utc = civil::now();
        if (!utc)
            return report(utc.error());
        const auto seconds = *utc / calendar::nanoseconds;
        const auto t = calendar::split(seconds);
        println("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z unix={}", t.year, t.month, t.day, t.hour,
                t.minute, t.second, seconds);
    }

    static void show_stats() {
        const auto s = statistics();

        println("cpus={} uptime_ms={} processes={} threads={} free_pages={} regions={} handles={} "
                "in_flight={}",
                s.cpus, s.uptime_ms, s.processes, s.threads, s.free_pages, s.memory_objects,
                s.handles, s.in_flight);

        println("switches={} preemptions={} submissions={} replies={}", s.context_switches,
                s.preemptions, s.submissions, s.replies);

        println(
            "ipc_routed={} ipc_ordered={} ipc_queued={} ipc_local={} ipc_remote={} ipc_grants={}",
            s.ipc_routed, s.ipc_ordered, s.ipc_queued, s.ipc_local, s.ipc_remote, s.ipc_grants);

        println("idle_polls={} idle_hits={} root_reuses={}", s.idle_polls, s.idle_hits,
                s.root_reuses);

        println("word_cached={} word_resolved={} word_ordered={} word_early={}", s.word_cached,
                s.word_resolved, s.word_ordered, s.word_early);

        println("pages_populated={} cow_copies={} forks={}", s.demand_faults, s.cow_copies,
                s.forks);

        println(
            "tlb_batches={} tlb_targets={} tlb_acks={} tlb_departures={} tlb_ipis={} tlb_full={}",
            s.tlb_batches, s.tlb_targets, s.tlb_acknowledged, s.tlb_departures, s.tlb_ipis,
            s.tlb_full);

        println("tlb_drains={} tlb_drain_targets={}", s.tlb_drains, s.tlb_drain_targets);
        for (unsigned i = 0; i < s.cpus; ++i) {
            const auto sample = cpu_statistics(i);
            if (!sample) {
                report(sample.error());
                return;
            }
            println("cpu{} switches={} ticks={}", i, sample->switches, sample->timer_irqs);
        }
    }

    void execute() {
        auto *args = input_;
        auto *cmd = word(args);
        if (!*cmd)
            return;
        if (session_.command(cmd, args, detached_)) {
            if (shell::Session::required() && !session_.active()) {
                copy_string(cwd_, sizeof(cwd_), "/");
                set_file_creation_mask(0022);
                detached_ = false;
            }
            return;
        }
        if ((equal(cmd, "cd") || equal(cmd, "umask")) && !session_.active())
            return report(Status::denied);
        if ((equal(cmd, "crash") || equal(cmd, "kill") || (equal(cmd, "clock") && *args)) &&
            !session_.administrator())
            return report(Status::denied);
        if (equal(cmd, "help")) {
            static constexpr char help[] =
                "Files    pwd  cd  ls  mkdir  touch  write  append  cat  cp  mv  rm  rmdir  sync\n"
                "Tools    ln [-s]  readlink  echo [-n]  true  false  whoami  groups\n"
                "Access   stat PATH  chmod MODE PATH  umask [MASK]  df\n"
                "Session  accounts  enroll USER  login USER  logout  id  passwd\n"
                "Admin    useradd USER [admin]  groupadd GROUP  join USER GROUP  disable USER\n"
                "Tasks    ps  run NAME [ARGS]  fg  bg NAME [ARGS]  kill PID  Ctrl+C to stop "
                "foreground\n"
                "Services svc [list|status [NAME]|start NAME|stop NAME|restart NAME]\n"
                "Time     clock [sync|set UNIX_SECONDS]\n"
                "System   stats  crash manager|tmpfs|serial "
                "[revoke]|echo|rtc|block|ext2|identity|shell  "
                "shutdown\n"
                "Checks   selftest  vmtest  forktest  dynamic  smp [stress]  bench\n"
                "Try      hello xCore  |  ls /boot  |  run fault page\n";
            print_bytes(help, sizeof(help) - 1);
        } else if (equal(cmd, "cd"))
            cd(args);
        else if (equal(cmd, "umask"))
            umask(args);
        else if (equal(cmd, "ps"))
            tasks();
        else if (equal(cmd, "clock"))
            civil_time(args);
        else if (equal(cmd, "stats"))
            show_stats();
        else if (equal(cmd, "svc"))
            services_command(args);
        else if (equal(cmd, "crash"))
            crash(args);
        else if (equal(cmd, "run") || equal(cmd, "bg"))
            run(args, equal(cmd, "bg"));
        else if (equal(cmd, "fg")) {
            if (*args)
                return line("usage: fg");
            if (!detached_)
                return line("no interrupted job");
            auto attach = message(ManagerOp::attach);
            observe(attach);
        } else if (equal(cmd, "kill")) {
            u64 pid;
            const auto *end = args + length(args);
            const auto [next, error] = std::from_chars(args, end, pid);
            if (error != std::errc{} || next != end || pid >> 63) {
                report(Status::invalid);
                return;
            }
            report(manager::kill(pid));
        } else if (equal(cmd, "shutdown")) {
            line("Shutting down xCore");
            const auto status = manager::shutdown();
            quitting_ = status == Status::ok;
            report(status);
        } else {
            // Undo the delimiter consumed by word(). Keep the original
            // bytes, including quoted paths and the unparsed text tail.
            if (*args)
                cmd[length(cmd)] = ' ';
            run(cmd, false);
        }
    }

    void control(char c) {
        if (c == '\n' && previous_cr_) {
            previous_cr_ = false;
            return;
        }
        previous_cr_ = c == '\r';
        if (c == '\r' || c == '\n') {
            print("\n");
            input_[used_] = 0;
            if (overflow_)
                line("error: command too long");
            else
                execute();
            used_ = 0;
            overflow_ = false;
            if (!quitting_)
                print(prompt);
        } else if (c == 3 || c == 21) {
            used_ = 0;
            overflow_ = false;
            print("^C\n");
            print(prompt);
        } else if (c == '\b' || c == 127) {
            if (used_) {
                do {
                    --used_;
                } while (used_ && (u8(input_[used_]) & 0xc0) == 0x80);
                print("\b \b");
            }
        }
    }

    void consume(const Message &input) {
        // Echo the accepted part of each printable run in one request.
        // Finish it before editing the line or dispatching a command.
        u32 i = 0;
        while (i < input.length && !quitting_) {
            const auto start = i;
            while (i < input.length && u8(input.text[i]) >= ' ' && input.text[i] != 127)
                ++i;
            if (i > start) {
                previous_cr_ = false;
                const auto accepted = min(i - start, sizeof(input_) - 1 - used_);
                memcpy(input_ + used_, input.text + start, accepted);
                used_ += accepted;
                overflow_ |= accepted < i - start;
                print_bytes(input.text + start, accepted);
            }
            if (i < input.length)
                control(input.text[i++]);
        }
    }

  public:
    void interact() {
        println("\nxCore  |  x86_64  |  {} CPUs\nType 'help' for commands.", cpu_count());
        session_.open();
        print(prompt);
        while (!quitting_) {
            auto event = session_.input();
            if (event.status == Status::too_large) {
                used_ = 0;
                overflow_ = previous_cr_ = false;
                line("\nerror: terminal input overflow");
                print(prompt);
                continue;
            }
            if (event.status == Status::peer_closed) {
                if (!manager::unit(ManagerOp::wait_ready, "serial"))
                    return;
                used_ = 0;
                overflow_ = previous_cr_ = false;
                print(prompt);
                continue;
            }
            if (event.status != Status::ok)
                return;
            if (event.message.length)
                consume(event.message);
            else
                print("\n{}", prompt);
        }
    }
};
} // namespace

int app_main(const abi::Startup &) {
    if (!announce_ready())
        return 1;
    Shell shell;
    shell.interact();
    return 0;
}
