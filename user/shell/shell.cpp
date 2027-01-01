#include "foreground.hpp"
#include "client/console.hpp"
#include "client/lifecycle.hpp"
#include "client/files.hpp"
#include "client/manager.hpp"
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
    bool detached_{};
    JobId last_job_{};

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

    static void list(const char *path) {
        u64 cursor = 0;
        do {
            auto page = fs::list(path, cursor);
            if (!page)
                return report(page.error());
            // A row fits the name, uint64 size and the fixed suffix.
            Text<1 + fs::entries_per_reply *(fs::name_size + 29)> out;
            for (usize i = 0; i < page->count; ++i) {
                const auto &entry = page->rows[i];
                out.append(entry.name);
                if (entry.directory)
                    out.append('/');
                else
                    out.append("  ").decimal(entry.size).append(" bytes");
                out.append('\n');
            }
            if (print_bytes(out.c_str(), out.size()) != Status::ok)
                return;
            cursor = page->next;
        } while (cursor);
    }

    static void cat(const char *path) {
        bool newline = false;
        for (u64 offset = 0;;) {
            auto part = fs::read(path, offset);
            if (!part) {
                report(part.error());
                return;
            }
            if (!offset && part->length >= 4 && memcmp(part->text, "\177ELF", 4) == 0) {
                line("ELF64 executable");
                return;
            }
            if (part->length) {
                if (print_bytes(part->text, part->length) != Status::ok)
                    return;
                newline = part->text[part->length - 1] == '\n';
            }
            if (part->length < abi::max_text) {
                if (!newline)
                    print("\n");
                return;
            }
            offset += part->length;
        }
    }

    void file_command(FileOp op, char *args) {
        const char *name = word(args);
        if (!*name && op != FileOp::list) {
            line("error: path required");
            return;
        }
        char path[fs::path_size];
        if (!absolute(name, path)) {
            report(Status::too_large);
            return;
        }
        if (*args && op != FileOp::write && op != FileOp::append) {
            report(Status::invalid);
            return;
        }
        if (op == FileOp::list)
            return list(path);
        if (op == FileOp::read)
            return cat(path);
        if (op == FileOp::stat) {
            auto info = fs::stat(path);
            if (!info)
                report(info.error());
            else if (!info->directory)
                report(Status::not_directory);
            else
                copy_string(cwd_, sizeof(cwd_), path);
            return;
        }
        report(fs::edit(op, path, args));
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
            Text<100> row;
            row.decimal(entry->pid())
                .append("  ")
                .append(entry->name())
                .append(entry->application() ? "  app  " : "  system  ")
                .decimal(entry->restarts());
            line(row.c_str());
            cursor = entry->next();
        }
    }

    void run(const char *command, bool background) {
        auto m = message(ManagerOp::run);
        if (!*command || !copy_string(m.text, sizeof(m.text), command)) {
            report(Status::invalid);
            return;
        }
        m.length = length(command);
        if (background) {
            Text<64> text;
            m.args[0] = 1;
            const auto response = request(service(Slot::manager), m);
            if (response.status == Status::ok)
                line(text.append("started pid=").decimal(response.message.args[0]).c_str());
            else
                report(manager::outcome(response.status));
            return;
        }
        if (detached_)
            return line("use fg to recover the previous job");
        if (last_job_.value == ~u64{})
            return report(Status::limit);
        ++last_job_.value;
        observe(m);
    }

    void observe(Message &m) {
        m.args[1] = last_job_.value;
        EventLoop loop;
        auto job = shell::foreground(loop, service(Slot::manager), service(Slot::terminal), m);
        if (!job && job.error() == Status::cancelled) {
            quitting_ = true;
            return;
        }
        Text<140> text;
        detached_ = !job || job->status == Status::interrupted;
        if (detached_) {
            if (!job)
                report(manager::outcome(job.error()));
            line(text.append("job ")
                     .decimal(last_job_.value)
                     .append(" interrupted, use fg to reattach")
                     .c_str());
            return;
        }
        if (job->status == Status::fault) {
            text.append("fault vector=").decimal(job->vector).append(" rip=").hex(job->ip);
            if (job->vector == 14)
                text.append(" address=").hex(job->address);
            line(text.c_str());
        } else if (job->status != Status::ok) {
            report(job->status);
        } else if (job->stop != shell::Stop::none && job->code == forced_exit) {
            line(job->stop == shell::Stop::interrupt ? "^C" : "terminal lost, job stopped");
        } else if (job->code) {
            line(text.append("exit=").decimal(job->code).c_str());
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
            Text<288> row;
            row.append(r.summary())
                .append(" pid=")
                .decimal(r.pid())
                .append(" runs=")
                .decimal(r.runs())
                .append(" restarts=")
                .decimal(r.restarts())
                .append(" failures=")
                .decimal(r.failures())
                .append(" kills=")
                .decimal(r.kills());
            line(row.c_str());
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
            line("usage: crash manager|tmpfs|serial [revoke]|echo|shell");
            return;
        }
        auto old = manager::unit(ManagerOp::unit_status, name);
        if (!old || !old->pid()) {
            report(Status::peer_closed);
            return;
        }
        auto event =
            request(service(entry->port), message(revoke ? FaultOp::revoke_io : FaultOp::crash));
        if (event.status != (revoke ? Status::ok : Status::peer_closed)) {
            report(event.status);
            return;
        }
        auto ready = manager::unit(ManagerOp::wait_ready, name, old->pid());
        if (ready) {
            Text<96> text;
            line(text.append(name)
                     .append(revoke ? " lease probe" : " disconnected")
                     .append(", replacement ready")
                     .c_str());
        } else
            report(ready.error());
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
            .decimal(s.forks);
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
            const auto sample = cpu_statistics(i);
            if (!sample) {
                report(sample.error());
                return;
            }
            text.clear();
            text.append("cpu")
                .decimal(i)
                .append(" switches=")
                .decimal(sample->switches)
                .append(" ticks=")
                .decimal(sample->timer_irqs);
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
                  "Tasks    ps  run NAME [ARGS]  fg  bg NAME [ARGS]  kill PID  Ctrl+C to stop "
                  "foreground\n"
                  "Services svc [list|status [NAME]|start NAME|stop NAME|restart NAME]\n"
                  "System   stats  crash manager|tmpfs|serial [revoke]|echo|shell  shutdown\n"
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
        else if (equal(cmd, "fg")) {
            if (*args)
                return line("usage: fg");
            if (!detached_)
                return line("no interrupted job");
            auto attach = message(ManagerOp::attach);
            observe(attach);
        } else if (equal(cmd, "kill")) {
            u64 pid;
            if (!number(args, pid) || pid >> 63) {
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
            Text<abi::max_text> command;
            command.append(cmd);
            if (*args)
                command.append(' ').append(args);
            run(command.c_str(), false);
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
                --used_;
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
            while (i < input.length && input.text[i] >= ' ' && input.text[i] <= '~')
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
        Text<100> text;
        text.append("\nxCore  |  x86_64  |  ")
            .decimal(cpu_count())
            .append(" CPUs\n"
                    "Type 'help' for commands.\n");
        print(text.c_str());
        print(prompt);
        while (!quitting_) {
            auto event = request(service(Slot::terminal), message(TerminalOp::input));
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
            consume(event.message);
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
