#include "client/console.hpp"
#include "client/lifecycle.hpp"
#include "protocol/files.hpp"
#include "protocol/fault.hpp"

namespace {
using namespace services;
constexpr const char *prompt = "xcore> ";

class Shell {
    char cwd_[fs::path_size] = "/";
    char input_[abi::max_text]{};
    usize used_{};
    bool previous_cr_{};
    bool overflow_{};
    bool quitting_{};

    bool absolute(const char *path, char *out) const {
        if (!copy_string(out, fs::path_size, path[0] == '/' ? "/" : cwd_))
            return false;
        usize n = length(out);
        while (*path) {
            if (*path == '/') {
                ++path;
                continue;
            }
            const char *part = path;
            while (*path && *path != '/')
                ++path;
            auto size = usize(path - part);
            if (size == 1 && part[0] == '.')
                continue;
            if (size == 2 && part[0] == '.' && part[1] == '.') {
                while (n > 1 && out[n - 1] != '/')
                    --n;
                if (n > 1)
                    --n;
                out[n] = 0;
                continue;
            }
            if (n + (n > 1) + size >= fs::path_size)
                return false;
            if (n > 1)
                out[n++] = '/';
            memcpy(out + n, part, size);
            n += size;
            out[n] = 0;
        }
        return true;
    }

    void file_command(FileOp op, char *args) {
        char *path = word(args);
        if (!*path && op != FileOp::list) {
            line("error: path required");
            return;
        }
        Message m = message(op);
        if (!absolute(path, m.text)) {
            report(Status::too_large);
            return;
        }
        if (op == FileOp::write || op == FileOp::append) {
            m.length = length(args);
            if (m.length > fs::payload) {
                report(Status::too_large);
                return;
            }
            memcpy(m.text + fs::path_size, args, m.length);
        } else if (*args) {
            report(Status::invalid);
            return;
        }
        bool newline = false;
        for (;;) {
            auto response = request(service(Slot::filesystem), m);
            auto &r = response.message;
            if (response.status != Status::ok) {
                report(response.status);
                return;
            }
            if (op == FileOp::stat) {
                if (r.args[0])
                    copy_string(cwd_, sizeof(cwd_), m.text);
                else
                    report(Status::not_directory);
                return;
            }
            if (op == FileOp::list) {
                if (!r.length)
                    return;
                Text<96> row;
                row.append(r.text);
                if (r.args[0])
                    row.append('/');
                else
                    row.append("  ").decimal(r.args[1]).append(" bytes");
                line(row.c_str());
                m.args[0] = r.args[2];
            } else if (op == FileOp::read) {
                if (r.length) {
                    if (!m.args[0] && r.length >= 4 && memcmp(r.text, "\177ELF", 4) == 0) {
                        line("ELF64 executable");
                        return;
                    }
                    print_bytes(r.text, r.length);
                    newline = r.text[r.length - 1] == '\n';
                }
                if (r.length < abi::max_text) {
                    if (!newline)
                        print("\n");
                    return;
                }
                m.args[0] += r.length;
            } else
                return;
        }
    }

    static void tasks() {
        auto m = message(ManagerOp::list_tasks);
        line("PID  NAME  KIND  RESTARTS");
        for (;;) {
            auto result = request(service(Slot::manager), m);
            if (result.status != Status::ok) {
                report(result.status);
                return;
            }
            auto &r = result.message;
            if (!r.length)
                return;
            Text<100> row;
            row.decimal(r.args[1])
                .append("  ")
                .append(r.text)
                .append(r.args[3] ? "  app  " : "  system  ")
                .decimal(r.args[2]);
            line(row.c_str());
            m.args[0] = r.args[0];
        }
    }

    static void run(const char *command, bool background) {
        auto m = message(ManagerOp::run);
        if (!*command || !copy_string(m.text, sizeof(m.text), command)) {
            report(Status::invalid);
            return;
        }
        m.length = length(command);
        m.args[0] = background;
        auto response = request(service(Slot::manager), m);
        const auto &r = response.message;
        Text<140> text;
        if (response.status == Status::fault) {
            text.append("fault vector=").decimal(r.op).append(" rip=").hex(r.args[1]);
            if (r.op == 14)
                text.append(" address=").hex(r.args[2]);
            line(text.c_str());
        } else if (response.status != Status::ok) {
            report(response.status);
        } else if (background) {
            line(text.append("started pid=").decimal(r.args[0]).c_str());
        } else if (r.args[0]) {
            line(text.append("exit=").decimal(r.args[0]).c_str());
        }
    }

    static Event unit_request(ManagerOp op, const char *name, u64 argument = 0) {
        auto query = message(op);
        query.args[0] = argument;
        copy_string(query.text, sizeof(query.text), name);
        return request(service(Slot::manager), query);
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
        if (*args || (op != ManagerOp::unit_status && !*name)) {
            report(Status::invalid);
            return;
        }
        u32 cursor = 0;
        for (;;) {
            auto result = unit_request(op, name, cursor);
            if (result.status != Status::ok) {
                report(result.status);
                return;
            }
            if (op == ManagerOp::unit_restart && equal(name, "shell")) {
                quitting_ = true;
                return;
            }
            const auto &r = result.message;
            if (!r.length)
                return;
            Text<288> row;
            row.append(r.text)
                .append(" pid=")
                .decimal(r.args[0])
                .append(" runs=")
                .decimal(r.args[1])
                .append(" restarts=")
                .decimal(u32(r.args[2]))
                .append(" failures=")
                .decimal(r.args[2] >> 32)
                .append(" kills=")
                .decimal(r.args[3]);
            line(row.c_str());
            if (*name)
                return;
            cursor = r.op;
        }
    }

    static void crash(const char *name) {
        if (equal(name, "shell"))
            __builtin_trap();
        const bool revoke = equal(name, "serial revoke");
        if (revoke)
            name = "serial";
        Slot slot;
        if (equal(name, "tmpfs") || equal(name, "fs"))
            slot = Slot::filesystem;
        else if (equal(name, "serial"))
            slot = Slot::terminal;
        else if (equal(name, "echo"))
            slot = Slot::echo;
        else {
            line("usage: crash tmpfs|serial [revoke]|echo|shell");
            return;
        }
        if (slot == Slot::filesystem)
            name = "tmpfs";
        auto old = unit_request(ManagerOp::unit_status, name);
        if (old.status != Status::ok || !old.message.args[0]) {
            report(Status::peer_closed);
            return;
        }
        auto event = request(service(slot), message(revoke ? FaultOp::revoke_io : FaultOp::crash));
        if (event.status != (revoke ? Status::ok : Status::peer_closed)) {
            report(event.status);
            return;
        }
        auto ready = unit_request(ManagerOp::wait_replacement, name, old.message.args[0]);
        if (ready.status == Status::ok) {
            Text<96> text;
            line(text.append(name)
                     .append(revoke ? " lease probe" : " disconnected")
                     .append(", replacement ready")
                     .c_str());
        } else
            report(ready.status);
    }

    static void show_stats() {
        const auto s = statistics();
        Text<224> text;
        text.append("cpus=")
            .decimal(s.cpus)
            .append(" uptime_ms=")
            .decimal(s.uptime_ms)
            .append(" processes=")
            .decimal(s.processes)
            .append(" threads=")
            .decimal(s.threads)
            .append(" free_pages=")
            .decimal(s.free_pages)
            .append(" regions=")
            .decimal(s.memory_objects)
            .append(" handles=")
            .decimal(s.handles)
            .append(" in_flight=")
            .decimal(s.in_flight);
        line(text.c_str());
        text.clear();
        text.append("switches=")
            .decimal(s.context_switches)
            .append(" preemptions=")
            .decimal(s.preemptions)
            .append(" submissions=")
            .decimal(s.submissions)
            .append(" replies=")
            .decimal(s.replies);
        line(text.c_str());
        text.clear();
        text.append("ipc_routed=")
            .decimal(s.ipc_routed)
            .append(" ipc_ordered=")
            .decimal(s.ipc_ordered)
            .append(" ipc_queued=")
            .decimal(s.ipc_queued)
            .append(" ipc_local=")
            .decimal(s.ipc_local)
            .append(" ipc_remote=")
            .decimal(s.ipc_remote)
            .append(" ipc_grants=")
            .decimal(s.ipc_grants);
        line(text.c_str());
        text.clear();
        text.append("idle_polls=")
            .decimal(s.idle_polls)
            .append(" idle_hits=")
            .decimal(s.idle_hits)
            .append(" root_reuses=")
            .decimal(s.root_reuses);
        line(text.c_str());
        text.clear();
        text.append("word_cached=")
            .decimal(s.word_cached)
            .append(" word_resolved=")
            .decimal(s.word_resolved)
            .append(" word_ordered=")
            .decimal(s.word_ordered)
            .append(" word_early=")
            .decimal(s.word_early);
        line(text.c_str());
        text.clear();
        text.append("pages_populated=")
            .decimal(s.demand_faults)
            .append(" cow_copies=")
            .decimal(s.cow_copies)
            .append(" forks=")
            .decimal(s.forks)
            .append(" parallel_peak=")
            .decimal(s.parallel_peak)
            .append(" kernel_parallel_peak=")
            .decimal(s.kernel_parallel_peak);
        line(text.c_str());
        text.clear();
        text.append("tlb_batches=")
            .decimal(s.tlb_batches)
            .append(" tlb_targets=")
            .decimal(s.tlb_targets)
            .append(" tlb_acks=")
            .decimal(s.tlb_acknowledged)
            .append(" tlb_departures=")
            .decimal(s.tlb_departures)
            .append(" tlb_ipis=")
            .decimal(s.tlb_ipis)
            .append(" tlb_full=")
            .decimal(s.tlb_full);
        line(text.c_str());
        text.clear();
        text.append("tlb_drains=")
            .decimal(s.tlb_drains)
            .append(" tlb_drain_targets=")
            .decimal(s.tlb_drain_targets);
        line(text.c_str());
        for (unsigned i = 0; i < s.cpus; ++i) {
            text.clear();
            text.append("cpu")
                .decimal(i)
                .append(" switches=")
                .decimal(s.switches[i])
                .append(" ticks=")
                .decimal(s.timer_irqs[i]);
            line(text.c_str());
        }
    }

    void execute() {
        auto *args = input_;
        auto *cmd = word(args);
        if (!*cmd)
            return;
        if (equal(cmd, "help")) {
            print("Files    pwd  cd  ls  mkdir  touch  write  append  cat  rm  rmdir\n"
                  "Tasks    ps  run NAME [ARGS]  bg NAME [ARGS]  kill PID\n"
                  "Services svc [list|status [NAME]|start NAME|stop NAME|restart NAME]\n"
                  "System   stats  crash tmpfs|serial [revoke]|echo|shell  shutdown\n"
                  "Checks   selftest  vmtest  forktest  dynamic  smp [stress]  bench\n"
                  "Try      hello xCore  |  ls /boot  |  run fault page\n");
        } else if (equal(cmd, "pwd"))
            line(cwd_);
        else if (equal(cmd, "cd"))
            file_command(FileOp::stat, args);
        else if (equal(cmd, "ls"))
            file_command(FileOp::list, args);
        else if (equal(cmd, "mkdir"))
            file_command(FileOp::mkdir, args);
        else if (equal(cmd, "touch"))
            file_command(FileOp::create, args);
        else if (equal(cmd, "write"))
            file_command(FileOp::write, args);
        else if (equal(cmd, "append"))
            file_command(FileOp::append, args);
        else if (equal(cmd, "cat"))
            file_command(FileOp::read, args);
        else if (equal(cmd, "rm"))
            file_command(FileOp::remove, args);
        else if (equal(cmd, "rmdir"))
            file_command(FileOp::rmdir, args);
        else if (equal(cmd, "ps"))
            tasks();
        else if (equal(cmd, "stats"))
            show_stats();
        else if (equal(cmd, "svc"))
            services_command(args);
        else if (equal(cmd, "crash"))
            crash(args);
        else if (equal(cmd, "run") || equal(cmd, "bg"))
            run(args, equal(cmd, "bg"));
        else if (equal(cmd, "kill")) {
            u32 pid;
            if (!number(args, pid)) {
                report(Status::invalid);
                return;
            }
            auto m = message(ManagerOp::kill);
            m.args[0] = pid;
            report(request(service(Slot::manager), m).status);
        } else if (equal(cmd, "shutdown")) {
            line("Shutting down xCore");
            const auto status =
                request(service(Slot::manager), message(ManagerOp::shutdown)).status;
            quitting_ = status == Status::ok;
            report(status);
        } else {
            Text<abi::max_text> command;
            command.append(cmd);
            if (*args)
                command.append(' ').append(args);
            run(command.c_str(), false);
        }
    }

    void consume(char c) {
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
                --used_;
                print("\b \b");
            }
        } else if (c >= ' ' && c <= '~') {
            if (used_ + 1 >= sizeof(input_)) {
                overflow_ = true;
                return;
            }
            input_[used_++] = c;
            print_bytes(&c, 1);
        }
    }

  public:
    void interact() {
        Text<100> text;
        text.append("\nxCore  |  x86_64  |  ")
            .decimal(statistics().cpus)
            .append(" CPUs\n"
                    "Type 'help' for commands.\n");
        print(text.c_str());
        print(prompt);
        while (!quitting_) {
            auto event = request(service(Slot::terminal), message(TerminalOp::input));
            if (event.status != Status::ok) {
                sleep_ms(10);
                continue;
            }
            for (u32 i = 0; i < event.message.length && !quitting_; ++i)
                consume(event.message.text[i]);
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
