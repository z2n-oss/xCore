#include "../../tools/manifest.hpp"
#include "../../user/supervisor/lifecycle.hpp"
#include "client/files.hpp"
#include <cstring>
#include <iostream>

namespace {
using namespace supervision;
using units_compiler::compile;

void check(bool result, const char *why) {
    if (!result)
        throw std::runtime_error(why);
}

void clients() {
    using namespace services;
    static_assert(binding(profile("serial"))->port == Slot::terminal);
    static_assert(binding(profile("tmpfs"))->port == Slot::filesystem);
    static_assert(binding(profile("echo"))->port == Slot::echo);
    static_assert(!binding(profile("shell")) && !binding(profile("unbound")));
    Message reply{};
    const auto end = fs::decode_entry(reply, 3, true);
    check(end && end->next == 0, "end of directory");
    check(!fs::decode_entry(reply, 0, false), "empty stat reply");
    reply.length = 3;
    copy_string(reply.text, sizeof(reply.text), "tmp");
    reply.args[0] = 1;
    reply.args[2] = 4;
    const auto entry = fs::decode_entry(reply, 3, true);
    check(entry && entry->directory && equal(entry->name, "tmp"), "directory reply");
    check(!fs::decode_entry(reply, 4, true), "duplicate directory position");
    reply.text[3] = 'x';
    check(!fs::decode_entry(reply, 3, true), "unterminated name");
    reply.length = abi::max_text;
    check(!fs::decode_entry(reply, 3, true), "oversized name");
}

void invalid(const std::string &text) {
    try {
        compile(text);
    } catch (const std::runtime_error &) {
        return;
    }
    throw std::runtime_error("invalid manifest accepted: " + text);
}

constexpr char source[] = R"(
[shell]
image=shell
after=serial
restart=always
[once]
image=probe
type=oneshot
after=tmpfs
[serial]
image=serial
restart=always
burst=1
window_ms=1000
[tmpfs]
image=tmpfs
restart=on-failure
timeout_ms=100
stop_ms=25
burst=2
backoff_ms=10
window_ms=1000
[echo]
image=echo
restart=on-failure
after=once
[recurring]
image=probe
type=periodic
period_ms=50
timeout_ms=100
stop_ms=20
after=once
autostart=no
)";

boot::Archive archive() {
    boot::Archive files{};
    for (auto image : {"shell", "serial", "tmpfs", "echo", "probe"}) {
        auto &entry = files.entries[files.count++];
        copy_string(entry.name, sizeof(entry.name), image);
    }
    return files;
}

bool load(Lifecycle &manager, const Manifest &manifest) {
    return manager.load({reinterpret_cast<const u8 *>(&manifest), manifest.size()}, archive());
}

void parsing() {
    invalid("");
    invalid("[a]\nimage=a\nafter=a");
    invalid("[a]\nimage=a\nafter=b\n[b]\nimage=b\nafter=a");
    invalid("[a]\nimage=a\nafter=missing");
    invalid("[a]\nimage=a\nafter=b b\n[b]\nimage=b");
    invalid("[a]\nimage=a\nimage=b");
    invalid("[a]\nimage=a\n[a]\nimage=b");
    invalid("[a]\nimage=../a");
    invalid("[a]\nimage=a\ntimeout_ms=4294967296");
    invalid("[a]\nimage=a\ntimeout_ms=-5");
    invalid("[a]\nimage=a\nunknown=x");
    invalid("[a]\nimage=a\ntype=periodic");
    invalid("[a]\nimage=a\nperiod_ms=10");
    invalid("[a]\nimage=a\ntype=oneshot\nrestart=always");
    invalid("[a]\nimage=a\nafter=b\n[b]\nimage=b\ntype=periodic\nperiod_ms=100");
    invalid("[a]\nimage=a\nburst=256");

    auto clean = compile(source);
    Lifecycle manager;
    check(load(manager, clean), "valid input rejected");
    Manifest decoded;
    u32 order[capacity]{};
    const auto *data = reinterpret_cast<const u8 *>(&clean);
    for (usize size = 0; size < clean.size(); ++size)
        check(!decoded.decode({data, size}, order), "truncated input");
    check(!decoded.decode({data, clean.size() + 1}, order), "trailing data");
    auto bad = clean;
    bad.header.version++;
    check(!load(manager, bad), "unsupported version");
    bad = clean;
    bad.units[0].after |= 1;
    check(!load(manager, bad), "cycle in binary");
    bad = clean;
    bad.units[1].after |= 1u << 31;
    check(!load(manager, bad), "invalid edge");
    bad = clean;
    std::memset(bad.units[1].args, 'a', sizeof(Unit::args));
    check(!load(manager, bad), "unterminated arguments");
    bad = clean;
    copy_string(bad.units[2].image, sizeof(Unit::image), "probe");
    check(!load(manager, bad), "bootstrap role substitution");
    bad = clean;
    copy_string(bad.units[1].image, sizeof(Unit::image), "shell");
    check(!load(manager, bad), "privileged program alias");
    bad = clean;
    copy_string(bad.units[1].image, sizeof(Unit::image), "missing");
    check(!load(manager, bad), "missing executable");

    for (const auto *name : {"serial", "shell"}) {
        bad = clean;
        bad.units[bad.find(name)].autostart = 0;
        check(!load(manager, bad), "disabled console service");
        bad = clean;
        bad.units[bad.find(name)].after |= 1u << bad.find("once");
        check(!load(manager, bad), "extra console dependency");
    }
    bad = clean;
    bad.units[bad.find("shell")].after = 0;
    check(!load(manager, bad), "shell without serial dependency");
    bad = clean;
    auto &tmp = bad.units[bad.find("tmpfs")];
    tmp.autostart = 0;
    copy_string(tmp.image, sizeof(tmp.image), "probe");
    check(!load(manager, bad), "substitution of a manual service image");
    check(!load(manager, compile("[serial]\nimage=serial")), "missing shell");
    check(!load(manager, compile("[shell]\nimage=shell")), "missing serial");
    const auto minimal = compile("[serial]\nimage=serial\n[shell]\nimage=shell\nafter=serial");
    Lifecycle console;
    check(load(console, minimal), "console-only service graph rejected");
}

struct Simulation {
    Lifecycle manager;
    u64 now{100};
    u32 serial{}, tmp{}, echo{}, once{}, shell{}, periodic{};

    u32 action(Action expected, const char *name = nullptr) {
        auto [op, index] = manager.next(now);
        if (op != expected)
            throw std::runtime_error("at ms=" + std::to_string(now) + " expected action " +
                                     std::to_string(u32(expected)) + ", got " +
                                     std::to_string(u32(op)) + " on " + manager.unit(index).name);
        if (name)
            check(equal(manager.unit(index).name, name), "unexpected action order");
        return index;
    }

    u32 launch(const char *name, u32 pid) {
        auto i = action(Action::launch, name);
        manager.launched(i, pid, now);
        return i;
    }

    void ready(u32 i, u32 pid) {
        check(manager.ready(i, pid, now) == Status::ok, "ready rejected");
        check(manager.ready(i, pid, now) == Status::conflict, "duplicate ready");
    }

    Simulation() {
        check(load(manager, compile(source)), "cannot load fixture");
        serial = launch("serial", 1);
        tmp = action(Action::launch, "tmpfs");
        manager.launched(tmp, i32(Status::no_memory), now);
        action(Action::idle);
        ready(serial, 1);
        shell = launch("shell", 5);
        ready(shell, 5);
        check(manager.instance(tmp).last == Cause::launch && manager.delay(now) == 10,
              "allocation failure stalled the console or lost its retry");
        now += 10;
        launch("tmpfs", 2);
        action(Action::idle);
        check(manager.ready(tmp, 42, now) == Status::conflict, "stale ready accepted");
        ready(tmp, 2);
        once = launch("once", 4);
        check(manager.ready(once, 4, now) == Status::conflict, "oneshot claimed readiness");
        action(Action::idle);
        manager.exited(once, 4, false, 0, now);
        echo = launch("echo", 3);
        ready(echo, 3);
        action(Action::idle);
        check(manager.delay(now) == forever, "unnecessary wakeup");
        periodic = manager.find("recurring");
    }
};

void timing() {
    Simulation s;
    auto &m = s.manager;
    m.command(s.periodic, Command::start, s.now);
    s.launch("recurring", 6);
    s.now += 70;
    s.action(Action::idle);
    m.exited(s.periodic, 6, false, 0, s.now);
    check(m.delay(s.now) == 50, "period not relative to completion");
    s.now += 49;
    s.action(Action::idle);
    ++s.now;
    s.launch("recurring", 7);
    s.now += 100;
    s.action(Action::notify, "recurring");
    s.now += 20;
    s.action(Action::kill, "recurring");
    s.action(Action::idle);
    m.exited(s.periodic, 7, false, 137, s.now);
    check(m.instance(s.periodic).last == Cause::run_timeout, "wrong job failure");
    m.command(s.tmp, Command::restart, s.now);
    s.action(Action::notify, "tmpfs");
    m.exited(s.tmp, 2, false, 0, s.now);
    s.launch("tmpfs", 8);
    m.exited(s.tmp, 2, false, 0, s.now);
    check(m.instance(s.tmp).pid == 8, "old exit changed new instance");
    s.now += 100;
    check(m.ready(s.tmp, 8, s.now) == Status::conflict, "late readiness");
    s.action(Action::notify, "tmpfs");
    m.exited(s.tmp, 8, false, 0, s.now);
    check(m.instance(s.tmp).last == Cause::start_timeout, "startup timeout lost");
    check(m.delay(s.now) == 10, "first backoff");
    s.now += 10;
    auto i = s.action(Action::launch, "tmpfs");
    m.launched(i, i32(Status::limit), s.now);
    check(m.delay(s.now) == 20, "launch failure backoff");
    s.now += 20;
    s.launch("tmpfs", 9);
    s.ready(s.tmp, 9);
    m.exited(s.tmp, 9, true, 6, s.now);
    check(m.instance(s.tmp).state == State::failed, "unbounded retries");
    check(m.command(s.tmp, Command::start, s.now) == Status::ok, "manual recovery");
    s.launch("tmpfs", 10);
    s.ready(s.tmp, 10);
    m.exited(s.tmp, 10, true, 6, s.now);
    check(m.delay(s.now) == 10, "rate limit did not reset");
    s.now += 1010;
    s.launch("tmpfs", 11);
    s.ready(s.tmp, 11);
    m.exited(s.tmp, 11, true, 6, s.now);
    check(m.delay(s.now) == 10, "old retries still count");
}

void stop() {
    Simulation s;
    auto &m = s.manager;
    check(m.command(s.serial, Command::stop, s.now) == Status::denied, "operator lockout");
    m.exited(s.serial, 1, true, 6, s.now);
    s.now += 25;
    s.launch("serial", 6);
    s.ready(s.serial, 6);
    m.exited(s.serial, 6, true, 6, s.now);
    check(m.delay(s.now) == 1000, "console cooldown");
    s.now += 1000;
    s.launch("serial", 7);
    s.ready(s.serial, 7);
    m.shutdown();
    s.action(Action::notify, "echo");
    s.now += 250;
    s.action(Action::kill, "echo");
    m.exited(s.echo, 3, false, 137, s.now);
    check(m.instance(s.echo).kills == 1, "missing forced stop");
    s.action(Action::notify, "tmpfs");
    m.exited(s.tmp, 2, false, 0, s.now);
    s.action(Action::notify, "shell");
    m.exited(s.shell, 5, false, 0, s.now);
    s.action(Action::notify, "serial");
    m.exited(s.serial, 7, false, 0, s.now);
    s.action(Action::power);
}
} // namespace

int main() try {
    clients();
    parsing();
    timing();
    stop();
    std::cout << "service manifest and lifecycle checks passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << "service check failed: " << error.what() << '\n';
    return 1;
}
