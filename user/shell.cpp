#include "protocol.hpp"
#include "tmpfs.hpp"

namespace {
using namespace services;
constexpr const char *prompt = "xcore> ";

class Shell {
    char cwd_[fs::path_size] = "/";
    char input_[abi::max_text]{};
    usize used_{};
    bool previous_cr_{};
    bool overflow_{};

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

    void file_command(Op op, char *args) {
        char *path = word(args);
        if (!*path && op != Op::list) {
            line("error: path required");
            return;
        }
        Message m = message(op);
        if (!absolute(path, m.text)) {
            report(Status::too_large);
            return;
        }
        if (op == Op::write || op == Op::append) {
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
            auto response = request(service(filesystem), m);
            auto &r = response.message;
            if (response.status != Status::ok) {
                report(response.status);
                return;
            }
            if (op == Op::stat) {
                if (r.args[0])
                    copy_string(cwd_, sizeof(cwd_), m.text);
                else
                    report(Status::not_directory);
                return;
            }
            if (op == Op::list) {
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
            } else if (op == Op::read) {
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
        auto m = message(Op::list_tasks);
        line("PID  NAME  KIND  RESTARTS");
        for (;;) {
            auto result = request(service(manager), m);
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
        auto m = message(Op::run);
        if (!*command || !copy_string(m.text, sizeof(m.text), command)) {
            report(Status::invalid);
            return;
        }
        m.length = length(command);
        m.args[0] = background;
        auto response = request(service(manager), m);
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

    static void crash(const char *name) {
        if (equal(name, "shell"))
            __builtin_trap();
        Slot slot;
        if (equal(name, "tmpfs") || equal(name, "fs"))
            slot = filesystem;
        else if (equal(name, "serial"))
            slot = terminal;
        else if (equal(name, "echo"))
            slot = echo;
        else {
            line("usage: crash tmpfs|serial|echo|shell");
            return;
        }
        auto event = request(service(slot), message(Op::crash));
        if (event.status != Status::peer_closed) {
            report(event.status);
            return;
        }
        Message probe = message(slot == terminal ? Op::print : slot == echo ? Op::ping : Op::stat);
        if (slot == filesystem)
            probe.text[0] = '/';
        for (int i = 0; i < 100; ++i) {
            if (request(service(slot), probe).status == Status::ok) {
                Text<96> text;
                line(text.append(name).append(" disconnected, replacement ready").c_str());
                return;
            }
            sleep_ms(5);
        }
        report(Status::timeout);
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
        text.append("pages_populated=")
            .decimal(s.demand_faults)
            .append(" cow_copies=")
            .decimal(s.cow_copies)
            .append(" forks=")
            .decimal(s.forks)
            .append(" parallel_peak=")
            .decimal(s.parallel_peak);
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
                  "System   stats  crash tmpfs|serial|echo|shell  shutdown\n"
                  "Checks   selftest  vmtest  forktest  dynamic  smp [stress]  bench\n"
                  "Try      hello xCore  |  ls /boot  |  run fault page\n");
        } else if (equal(cmd, "pwd"))
            line(cwd_);
        else if (equal(cmd, "cd"))
            file_command(Op::stat, args);
        else if (equal(cmd, "ls"))
            file_command(Op::list, args);
        else if (equal(cmd, "mkdir"))
            file_command(Op::mkdir, args);
        else if (equal(cmd, "touch"))
            file_command(Op::create, args);
        else if (equal(cmd, "write"))
            file_command(Op::write, args);
        else if (equal(cmd, "append"))
            file_command(Op::append, args);
        else if (equal(cmd, "cat"))
            file_command(Op::read, args);
        else if (equal(cmd, "rm"))
            file_command(Op::remove, args);
        else if (equal(cmd, "rmdir"))
            file_command(Op::rmdir, args);
        else if (equal(cmd, "ps"))
            tasks();
        else if (equal(cmd, "stats"))
            show_stats();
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
            auto m = message(Op::kill);
            m.args[0] = pid;
            report(request(service(manager), m).status);
        } else if (equal(cmd, "shutdown")) {
            line("Shutting down xCore");
            report(request(service(manager), message(Op::shutdown)).status);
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
        for (;;) {
            auto event = request(service(terminal), message(Op::input));
            if (event.status != Status::ok) {
                sleep_ms(10);
                continue;
            }
            for (u32 i = 0; i < event.message.length; ++i)
                consume(event.message.text[i]);
        }
    }
};
} // namespace

int app_main(const abi::Startup &) {
    Shell shell;
    shell.interact();
    return 0;
}
