#pragma once
#include <charconv>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <utility>

#include <xc/ownership.hpp>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <poll.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace checks {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Arguments = std::vector<std::string>;

inline void require(bool valid, const std::string &description) {
    if (!valid)
        throw std::runtime_error(description);
}

inline void contains(std::string_view text, std::string_view expected) {
    if (text.find(expected) == std::string_view::npos)
        throw std::runtime_error("missing '" + std::string(expected) + "' in '" +
                                 std::string(text) + "'");
}

[[noreturn]] inline void system_error(const char *what) {
    throw std::system_error(errno, std::generic_category(), what);
}

inline std::string_view output_row(std::string_view text, std::string_view prefix) {
    while (!text.empty()) {
        const auto row = text.substr(0, text.find('\n'));
        if (row.starts_with(prefix))
            return row;
        if (row.size() == text.size())
            break;
        text.remove_prefix(row.size() + 1);
    }
    throw std::runtime_error("missing output row " + std::string(prefix));
}

inline uint64_t field(std::string_view text, std::string_view name) {
    // Some keys include a qualifier, for example "cpu3 switches=".
    const auto separator = [](char ch) { return ch == ' ' || ch == '\n'; };
    auto pos = text.find(name);
    while (pos != text.npos && pos && !separator(text[pos - 1]))
        pos = text.find(name, pos + 1);
    if (pos == text.npos)
        throw std::runtime_error("missing field " + std::string(name));
    text.remove_prefix(pos + name.size());
    uint64_t number{};
    const auto *end = text.data() + text.size();
    const auto [next, error] = std::from_chars(text.data(), end, number);
    if (error != std::errc{} || (next != end && !separator(*next)))
        throw std::runtime_error("invalid number after " + std::string(name));
    return number;
}

inline uint64_t logged_hex(std::string_view log, std::string_view marker) {
    const auto offset = log.find(marker);
    require(offset != log.npos, "missing kernel log entry " + std::string(marker));
    log.remove_prefix(offset + marker.size());
    const auto line = log.substr(0, log.find('\n'));
    uint64_t value{};
    const auto *end = line.data() + line.size();
    const auto [next, error] = std::from_chars(line.data(), end, value, 16);
    require(error == std::errc{} && next == end, "invalid log entry " + std::string(marker));
    return value;
}

struct Config {
    std::string mode, cpus, accelerator;
    fs::path dir, firmware_config;
    Arguments qemu;

    fs::path path(const std::string &extension) const {
        return dir / "checks" / (mode + "-" + accelerator + extension);
    }
};

// The KVM overlap checks need simultaneous host execution. Running every
// QEMU configuration at once oversubscribes small hosts. Serialize guests
// in one build directory, including benchmark drivers. Host tests can run
// concurrently. The directory descriptor closes on exec and on test exit.
[[nodiscard]] inline auto reserve_machine(const Config &config) {
    xc::UniqueResource<DIR *, closedir> directory(opendir((config.dir / "checks").c_str()));
    if (!directory)
        system_error("open checks directory");
    while (flock(dirfd(directory.get()), LOCK_EX) < 0)
        if (errno != EINTR)
            system_error("reserve QEMU execution slot");
    return directory;
}

class Pipe {
    int fd_[2];

  public:
    Pipe() {
        if (pipe2(fd_, O_CLOEXEC) < 0)
            system_error("pipe");
    }

    Pipe(const Pipe &) = delete;
    Pipe &operator=(const Pipe &) = delete;

    ~Pipe() {
        close_end(0);
        close_end(1);
    }

    int read_fd() const { return fd_[0]; }

    int write_fd() const { return fd_[1]; }

    void close_end(int which) {
        if (fd_[which] != -1)
            close(fd_[which]);
        fd_[which] = -1;
    }
};

class Child {
    pid_t pid_{-1};

    static pid_t spawn(Arguments arguments, int input = STDIN_FILENO, int output = STDOUT_FILENO) {
        std::vector<char *> argv;
        for (auto &arg : arguments)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        const auto parent = getpid();
        const auto pid = fork();
        if (pid < 0)
            system_error("fork");
        if (pid)
            return pid;
        // Do not leave a headless guest behind on test cancellation.
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent ||
            dup2(input, STDIN_FILENO) < 0 || dup2(output, STDOUT_FILENO) < 0 ||
            dup2(output, STDERR_FILENO) < 0)
            _exit(126);
        std::signal(SIGPIPE, SIG_DFL);
        execvp(argv[0], argv.data());
        _exit(127);
    }

  public:
    Child() = default;
    Child(const Child &) = delete;
    Child &operator=(const Child &) = delete;

    ~Child() {
        if (pid_ <= 0)
            return;
        kill(pid_, SIGKILL);
        while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
        }
    }

    void start(Arguments command, int input = STDIN_FILENO, int output = STDOUT_FILENO) {
        require(pid_ == -1, "child already running");
        pid_ = spawn(std::move(command), input, output);
    }

    // Optional reproducibility control. Pin only this QEMU child's KVM
    // vCPU threads. Leave emulation and I/O workers on the original mask.
    void pin_cpus(unsigned count) const {
        const char *mapping = std::getenv("XCORE_VCPU_MAP");
        if (!mapping)
            return;
        std::string_view cpus(mapping);
        cpu_set_t allowed, used;
        if (sched_getaffinity(0, sizeof(allowed), &allowed))
            system_error("read host CPU affinity");
        CPU_ZERO(&used);
        const auto tasks = fs::path("/proc") / std::to_string(pid_) / "task";
        for (unsigned index = 0; index < count; ++index) {
            const auto item = cpus.substr(0, cpus.find(','));
            unsigned core{};
            auto end = item.data() + item.size();
            auto parsed = std::from_chars(item.data(), end, core);
            require(parsed.ec == std::errc{} && parsed.ptr == end && core < CPU_SETSIZE &&
                        CPU_ISSET(core, &allowed) && !CPU_ISSET(core, &used),
                    "XCORE_VCPU_MAP needs distinct CPUs in the host affinity mask");
            CPU_SET(core, &used);
            const bool last = index + 1 == count;
            require((item.size() == cpus.size()) == last,
                    "XCORE_VCPU_MAP requires one host CPU per guest CPU");
            if (!last)
                cpus.remove_prefix(item.size() + 1);
            const auto name = "CPU " + std::to_string(index) + "/KVM";
            bool found = false;
            for (const auto &task : fs::directory_iterator(tasks)) {
                std::ifstream comm(task.path() / "comm");
                std::string label;
                if (std::getline(comm, label) && label == name) {
                    const auto tid = std::stoi(task.path().filename().string());
                    cpu_set_t requested;
                    CPU_ZERO(&requested);
                    CPU_SET(core, &requested);
                    if (sched_setaffinity(tid, sizeof(requested), &requested))
                        system_error("pin KVM thread");
                    found = true;
                    break;
                }
            }
            require(found, "XCORE_VCPU_MAP could not find QEMU thread " + name);
        }
    }

    bool exited(std::chrono::seconds timeout) {
        require(pid_ > 0, "no child to wait for");
        auto deadline = Clock::now() + timeout;
        for (;;) {
            int status;
            const auto result = waitpid(pid_, &status, WNOHANG);
            if (result == pid_) {
                pid_ = -1;
                return WIFEXITED(status) && WEXITSTATUS(status) == 0;
            }
            if (result < 0 && errno != EINTR)
                system_error("waitpid");
            if (Clock::now() >= deadline)
                return false;
            poll(nullptr, 0, 10);
        }
    }
};

class Guest {
    static constexpr std::string_view prompt = "xcore> ";
    const unsigned long cpus_;
    Pipe input_, output_;
    std::ofstream transcript_;
    std::string pending_;
    bool confidential_{};
    Child child_;

    void transmit(std::string_view line) {
        for (size_t offset = 0; offset < line.size();) {
            const auto count = write(input_.write_fd(), line.data() + offset, line.size() - offset);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                system_error("write serial");
            offset += count;
        }
    }

    void send(std::string line) {
        line += '\r';
        transmit(line);
    }

    std::string until(std::string_view marker, std::chrono::seconds timeout) {
        const auto deadline = Clock::now() + timeout;
        for (;;) {
            const auto end = pending_.find(marker);
            if (end != pending_.npos) {
                auto result = pending_.substr(0, end);
                pending_.erase(0, end + marker.size());
                return result;
            }
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now())
                    .count();
            require(remaining > 0, "timeout waiting for " + std::string(marker) + "\n" +
                                       (confidential_ ? "[redacted]" : pending_));
            pollfd serial{output_.read_fd(), POLLIN, 0};
            const auto ready = poll(&serial, 1, int(remaining));
            if (!ready || (ready < 0 && errno == EINTR))
                continue;
            if (ready < 0)
                system_error("poll serial");
            char bytes[4096];
            const auto n = read(serial.fd, bytes, sizeof(bytes));
            if (n < 0 && errno == EINTR)
                continue;
            require(n > 0, "QEMU disconnected\n" + (confidential_ ? "[redacted]" : pending_));
            for (ssize_t i = 0; i < n; ++i) {
                if (bytes[i] == '\r')
                    continue;
                pending_.push_back(bytes[i]);
                if (!confidential_)
                    transcript_.put(bytes[i]);
            }
            transcript_.flush();
            require(pending_.size() <= 1024 * 1024, "unbounded console output");
        }
    }

  public:
    explicit Guest(const Config &config, const std::string &suffix = "", const fs::path &disk = {})
        : cpus_(std::stoul(config.cpus)), transcript_(config.path(suffix + ".serial.txt")) {
        require(bool(transcript_), "cannot create transcript");
        auto command = config.qemu;
        constexpr std::string_view marker = "@XCORE_TEST_DISK@";
        unsigned replaced = 0;
        for (auto &argument : command) {
            if (!argument.ends_with(marker))
                continue;
            require(disk.is_absolute() && fs::is_regular_file(disk) && !fs::is_symlink(disk),
                    "invalid private test disk");
            std::string encoded;
            for (auto ch : disk.native()) {
                if (ch == ',')
                    encoded += ',';
                encoded += ch;
            }
            argument.replace(argument.size() - marker.size(), marker.size(), encoded);
            ++replaced;
        }
        require(replaced == unsigned(!disk.empty()), "unexpected disposable disk count");
        child_.start(std::move(command), input_.read_fd(), output_.write_fd());
        input_.close_end(0);
        output_.close_end(1);
    }

    Guest(const Guest &) = delete;
    Guest &operator=(const Guest &) = delete;

    unsigned long cpus() const { return cpus_; }

    void boot(std::string_view outcome = "complete  last=success") {
        const auto welcome = until(prompt, 45s);
        contains(welcome, "xCore  |  x86_64  |  " + std::to_string(cpus_) + " CPUs");
        child_.pin_cpus(cpus_);
        // The prompt guarantees a console. Wait for the independent probe
        // before taking resource counts or running service workloads.
        const auto deadline = Clock::now() + 10s;
        for (;;) {
            const auto status = expect("svc status boot-check", "boot-check  oneshot  ");
            if (status.contains("complete") || status.contains("failed")) {
                contains(status, outcome);
                return;
            }
            require(Clock::now() < deadline, "boot probe did not finish\n" + status);
            poll(nullptr, 0, 10);
        }
    }

    std::string receive(const std::string &line) {
        auto response = until(prompt, 30s);
        require(response.starts_with(line + "\n"),
                "bad command echo for " + line + "\n" + response);
        response.erase(0, line.size() + 1);
        return response;
    }

    // Keep the entire conversation out of the transcript even when a
    // faulty guest echoes the input, hangs or exits during a challenge.
    void challenge(const std::string &line,
                   std::initializer_list<std::pair<std::string_view, std::string_view>> entries,
                   std::string_view outcome) {
        send(line);
        bool first = true;
        for (const auto &[question, answer] : entries) {
            const auto prefix = until(question, 8s);
            require(prefix == (first ? line + "\n" : "\n"), "unexpected password echo for " + line);
            first = false;
            confidential_ = true;
            if (answer.ends_with('\003'))
                transmit(answer); // Ctrl-C completes the read without a terminator.
            else
                send(std::string(answer));
        }
        const auto result = until(prompt, 15s);
        require(result.starts_with("\n") && result.substr(1).starts_with(outcome),
                "unexpected password result for " + line + ", expected " + std::string(outcome));
        for (const auto &[question, answer] : entries)
            require(answer.empty() || !result.contains(answer), "password echoed by guest");
        confidential_ = false;
        transcript_ << "[hidden input verified] " << outcome << '\n' << prompt << std::flush;
    }

    std::string command(const std::string &line) {
        send(line);
        return receive(line);
    }

    std::pair<std::string, std::string> pipeline(const std::string &first,
                                                 const std::string &next) {
        send(first + '\r' + next);
        return {receive(first), receive(next)};
    }

    // Exercise both buffered ETX and a control character sent after the
    // application has started. In either case, queue the next command too.
    std::string interrupt(const std::string &line, const std::string &next,
                          std::string_view started = {}) {
        if (started.empty()) {
            send(line + "\r\n\003" + next);
            contains(receive(line), "^C\n");
        } else {
            send(line);
            contains(until(started, 5s), line + '\n');
            send("\003" + next);
            contains(until(prompt, 5s), "^C\n");
        }
        return receive(next);
    }

    std::string expect(const std::string &line, const std::string &part) {
        auto text = command(line);
        contains(text, part);
        return text;
    }

    std::string sample(const std::string &line, const std::string &marker) {
        auto text = command(line);
        const auto summary = output_row(text, marker + " PASS ");
        require(field(summary, "cpus=") == cpus_, "wrong CPU count in " + line);
        return text;
    }

    void quiet(const std::string &line) {
        auto response = command(line);
        require(response.empty(), line + " failed\n" + response);
    }

    void shutdown() {
        send("shutdown");
        until("Shutting down xCore", 10s);
        require(child_.exited(10s), "guest did not power off cleanly");
    }
};

inline std::string progress(Guest &guest, std::string_view wanted) {
    const auto limit = Clock::now() + 10s;
    for (;;) {
        const auto report = guest.command("cat /tmp/progress");
        if (report.starts_with(wanted))
            return report;
        require(Clock::now() < limit,
                "client stopped before " + std::string(wanted) + " (" + report + ")");
        poll(nullptr, 0, 1);
    }
}
} // namespace checks
