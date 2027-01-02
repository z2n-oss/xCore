#include "../../tools/manifest.hpp"
#include "../../tools/archive.hpp"
#include "supervisor/children.hpp"
#include "supervisor/controls.hpp"
#include "supervisor/foreground.hpp"
#include "supervisor/policy.hpp"
#include "services/rtc/device.hpp"
#include "protocol/civil_time.hpp"
#include <cstring>
#include <iostream>
#include <cstdlib>
#include <map>
#include <random>

void check_recovery(const supervision::Catalog &config);

namespace {
bool fail_storage;
xc::usize budget = ~xc::usize{};
xc::usize allocations;
} // namespace

void *xc::allocate_bytes(usize bytes, usize alignment) {
    if (fail_storage || !budget || alignment > alignof(max_align_t))
        return nullptr;
    if (budget != ~usize{})
        --budget;
    auto *allocation = std::malloc(bytes);
    allocations += allocation != nullptr;
    return allocation;
}

void xc::free_bytes(void *pointer) {
    allocations -= pointer != nullptr;
    std::free(pointer);
}

namespace {
using namespace supervision;
using units_compiler::compile;

void check(bool result, const char *why) {
    if (!result)
        throw std::runtime_error(why);
}

using namespace services;
static_assert(binding(profile("serial"))->port == Slot::terminal);
static_assert(binding(profile("ext2"))->port == Slot::root && reserved("ext2"));
static_assert(binding(profile("fat32"))->port == Slot::root && reserved("fat32"));
static_assert(binding(profile("identity"))->port == Slot::identity && reserved("identity"));
static_assert(binding(profile("tmpfs"))->port == Slot::filesystem);
static_assert(binding(profile("echo"))->port == Slot::echo);
static_assert(binding(profile("rtc"))->port == Slot::rtc && reserved("rtc"));
static_assert(!binding(profile("shell")) && !binding(profile("unbound")));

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
image=echod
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
    static const auto files = packing::encode(
        {{"shell", {}}, {"serial", {}}, {"tmpfs", {}}, {"echo", {}}, {"echod", {}}, {"probe", {}}});
    return boot::Archive::view({files.data(), files.size()});
}

Result<Catalog> load(const std::vector<u8> &data) {
    return Catalog::decode({data.data(), data.size()}, archive());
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
    invalid("[a]\nimage=a\ntimeout_ms=0");
    invalid("[a]\nimage=a\nstop_ms=0");
    invalid("[a]\nimage=a\nbackoff_ms=0");
    check(load(compile(std::string{source} + "[job]\nimage=probe\ntype=periodic\nperiod_ms=1\n"
                                             "timeout_ms=1\nstop_ms=1\nbackoff_ms=1"))
              .has_value(),
          "positive millisecond durations rejected");
    invalid("[a]\nimage=a\nperiod_ms=10");
    invalid("[a]\nimage=a\ntype=oneshot\nrestart=always");
    invalid("[a]\nimage=a\nafter=b\n[b]\nimage=b\ntype=periodic\nperiod_ms=100");
    invalid("[a]\nimage=a\nburst=256");

    invalid("max_applications=-1\n[a]\nimage=probe");
    invalid("max_applications=1\nmax_applications=1\n[a]\nimage=probe");
    invalid("[a]\nmax_applications=1\nimage=probe");
    const auto clean = compile(source);
    check(load(clean).has_value(), "valid input rejected");
    Manifest decoded;
    const auto *data = clean.data();
    for (usize size = 0; size < clean.size(); ++size)
        check(!decoded.decode({data, size}), "truncated input");
    check(!decoded.decode({data, clean.size() + 1}), "trailing data");
    check(!decoded.decode({data + 1, clean.size() - 1}), "unaligned input");
    check(decoded.decode({data, clean.size()}), "valid records rejected");
    auto reject = [&](usize offset, auto edit) {
        auto bad = clean;
        edit(bad.data() + offset);
        check(!load(bad), "malformed graph accepted");
    };
    auto header = [&](auto edit) {
        reject(0, [&](u8 *at) {
            Header h{};
            std::memcpy(&h, at, sizeof(h));
            edit(h);
            std::memcpy(at, &h, sizeof(h));
        });
    };
    header([](Header &h) { --h.version; });
    header([](Header &h) { h.count = ~u32{}; });
    header([](Header &h) { h.edges = ~u32{}; });
    auto change = [&](const char *name, auto edit) {
        const auto id = decoded.find(name);
        check(id < decoded.header.count, "bad graph fixture");
        reject(sizeof(Header) + id * sizeof(Unit), [&](u8 *at) {
            Unit unit{};
            std::memcpy(&unit, at, sizeof(unit));
            edit(unit);
            std::memcpy(at, &unit, sizeof(unit));
        });
    };
    static_assert(!reserved("echo") && reserved("echod"));
    change("echo", [](Unit &s) { copy_string(s.image, sizeof(s.image), "echo"); });
    change("once", [](Unit &s) { copy_string(s.image, sizeof(s.image), "echod"); });
    change("shell", [](Unit &s) { s.rank = ~u32{}; });
    change("serial", [](Unit &s) { s.end = 0; });
    change("echo", [](Unit &s) { s.end = ~u32{}; });
    change("once", [](Unit &s) { std::memset(s.args, 'a', sizeof(s.args)); });
    change("serial", [](Unit &s) { copy_string(s.image, sizeof(s.image), "probe"); });
    change("once", [](Unit &s) { copy_string(s.image, sizeof(s.image), "shell"); });
    change("once", [](Unit &s) { copy_string(s.image, sizeof(s.image), "missing"); });
    change("serial", [](Unit &s) { s.autostart = 0; });
    change("shell", [](Unit &s) { s.autostart = 0; });
    change("tmpfs", [](Unit &s) {
        s.autostart = 0;
        copy_string(s.image, sizeof(s.image), "probe");
    });
    // Inject invalid prerequisite, topological and lexical indexes.
    const auto edges = sizeof(Header) + decoded.header.count * sizeof(Unit);
    const auto order = edges + decoded.header.edges * sizeof(u32);
    const auto names = order + decoded.header.count * sizeof(u32);
    for (const auto offset : {edges, order, names})
        reject(offset, [](u8 *at) { std::memset(at, 0xff, sizeof(u32)); });
    reject(edges, [](u8 *at) { std::memset(at, 0, sizeof(u32)); });
    for (const auto offset : {order, names})
        reject(offset, [](u8 *at) { std::memcpy(at, at + sizeof(u32), sizeof(u32)); });
    check(!load(compile("[serial]\nimage=serial\n[shell]\nimage=shell")), "shell without serial");
    check(!load(compile("[serial]\nimage=serial\n[shell]\nimage=shell\nafter=serial tmpfs\n"
                        "[tmpfs]\nimage=tmpfs")),
          "extra console dependency");
    check(!load(compile("[serial]\nimage=serial\nafter=tmpfs\n[shell]\nimage=shell\nafter=serial\n"
                        "[tmpfs]\nimage=tmpfs")),
          "serial dependency");
    check(!load(compile("[serial]\nimage=serial")), "missing shell");
    check(!load(compile("[shell]\nimage=shell")), "missing serial");
    const auto minimal = compile("[serial]\nimage=serial\n[shell]\nimage=shell\nafter=serial");
    check(load(minimal).has_value(), "console-only service graph rejected");
}

Catalog fixture() {
    static const auto data = compile(source);
    auto model = load(data);
    check(model.has_value(), "cannot load fixture");
    return std::move(*model);
}

Lifecycle simulation(const Catalog &config) {
    auto manager = Lifecycle::create(config);
    check(manager.has_value(), "cannot allocate service state");
    return std::move(*manager);
}

void readiness() {
    static_assert(Policy::manager_badge(Profile::shell) == Badge::control);
    static_assert(Policy::manager_badge(Profile::terminal) == Badge::lifecycle);
    static_assert(Policy::manager_badge(Profile::regular) == Badge::lifecycle);
    const auto catalog = fixture();
    auto manager = simulation(catalog);
    const auto [action, serial] = manager.next(100);
    check(action == Action::launch && serial == *catalog.find("serial"), "first launch");
    check(catalog.image(serial) == u32(archive().find("serial")) &&
              catalog.find("absent") == std::unexpected(Status::missing),
          "service catalog mismatch");
    manager.launched(serial, 22, 100);
    const auto &s = manager.instance(serial);
    const auto deadline = s.deadline;
    auto attempt = [&](u64 pid, Status validation, Status ack, Status publish, Status expected) {
        unsigned phase = 0;
        auto acknowledge = [&](Status rc) {
            check(!phase && rc == validation && s.state == State::starting, "bad ready reply");
            phase = 1;
            return ack;
        };
        auto expose = [&] {
            check(phase == 1 && ack == Status::ok && validation == Status::ok &&
                      s.state == State::starting && manager.blocked(catalog.shell()),
                  "premature publication or readiness");
            phase = 2;
            return publish;
        };
        check(manager.ready(serial, pid, 110, acknowledge, expose) == expected,
              "wrong ready result");
        check(phase == (validation == Status::ok && ack == Status::ok ? 2u : 1u),
              "missing acknowledgement or publication");
        if (expected != Status::ok)
            check(s.state == State::starting && s.deadline == deadline &&
                      manager.blocked(catalog.shell()),
                  "failed ready lost startup timeout or admitted shell");
    };
    attempt(21, Status::conflict, Status::ok, Status::ok, Status::conflict);
    attempt(22, Status::ok, Status::denied, Status::ok, Status::denied);
    attempt(22, Status::ok, Status::ok, Status::missing, Status::missing);
    attempt(22, Status::ok, Status::ok, Status::ok, Status::ok);
    check(s.state == State::running && s.deadline == forever && !manager.blocked(catalog.shell()),
          "successful publication did not commit");
    for (const auto failure : {Status::denied, Status::missing}) {
        auto stalled = simulation(catalog);
        const auto first = stalled.next(100);
        stalled.launched(first.index, 22, 100);
        const auto rc = stalled.ready(
            serial, 22, 110,
            [&](Status) { return failure == Status::denied ? failure : Status::ok; },
            [&] { return failure; });
        const auto timeout = stalled.next(deadline);
        check(rc == failure && timeout.action == Action::notify && timeout.index == serial &&
                  stalled.instance(serial).stopping == Cause::start_timeout,
              "failed ready evaded the startup timeout");
    }
}

void children() {
    const auto files = archive();
    check(Policy::application(files, "probe") == u32(files.find("probe")) &&
              Policy::application(files, "/boot/serial") == std::unexpected(Status::denied) &&
              Policy::application(files, "shell") == std::unexpected(Status::denied) &&
              Policy::application(files, "absent") == std::unexpected(Status::missing),
          "application launch policy");

    Children table;
    auto fail = []() -> Result<u64> { return std::unexpected(Status::limit); };
    check(table.launch(3, 4, fail) == std::unexpected(Status::limit) && table.empty(),
          "failed launch occupied a slot");
    auto start = []() -> Result<u64> { return 7; };
    check(table.launch(3, 4, start) == 7 && !table.find(7)->ordinary(), "service registration");
    check(table.forked(71, 2) == Status::ok && table.forked(71, 3) == Status::conflict &&
              table.find(71)->ordinary() && table.find(71)->image == 2,
          "fork registration or duplicate birth");
    check(table.remove(7).unit == 4 && !table.remove(7).pid && table.find(71) && !table.find(0) &&
              !table.find(0x100000047ull),
          "stale or truncated PID changed a colliding entry");
    check(table.forked(135, 0) == Status::ok && table.remove(71).pid == 71 && table.find(135) &&
              !table.find(7),
          "reused ID bucket");
    Children limited(2);
    const auto never = []() -> Result<u64> {
        throw std::runtime_error("launched before reserving a child record");
    };
    fail_storage = true;
    check(limited.launch(3, 4, never) == std::unexpected(Status::no_memory) &&
              limited.forked(3, 5) == Status::no_memory && limited.empty(),
          "allocation failure advanced child state");
    fail_storage = false;
    check(limited.forked(7, 1) == Status::ok && limited.forked(71, 2) == Status::ok &&
              limited.forked(7, 3) == Status::conflict &&
              limited.launch(3, Child::application, never) == std::unexpected(Status::limit) &&
              limited.forked(9, 3) == Status::limit,
          "application quota");
    constexpr u64 next = 0x100000007ull;
    check(limited.launch(2, 4, [&]() -> Result<u64> { return next; }) == next &&
              limited.remove(7).ordinary() && limited.find(next) &&
              limited.remove(next).unit == 4 && limited.forked(9, 3) == Status::ok,
          "quota prevented service recovery or truncated a PID");

    // Sorted IDs, reused low words and sparse keys all stay live across
    // growth. Compare with an independent model after each mutation.
    std::map<u64, u32> active;
    const Child *stable = table.find(135);
    active.emplace(135, 0);
    for (u64 i = 1; i <= 4096; ++i) {
        const auto pid = (i << 32) | 135;
        check(table.forked(pid, u32(i)) == Status::ok && table.find(135) == stable,
              "child identity changed during growth");
        active.emplace(pid, u32(i));
    }
    std::mt19937_64 random(19);
    for (unsigned i = 0; i < 16384; ++i) {
        const auto pid = ((random() % 8192) << 32) | 135;
        const auto old = active.find(pid);
        if (old != active.end()) {
            const auto child = table.remove(pid);
            check(child.pid == pid && child.image == old->second && !table.find(pid), "remove");
            active.erase(old);
        } else {
            check(table.forked(pid, i) == Status::ok, "birth");
            active.emplace(pid, i);
        }
        u64 cursor = random() % (8192ull << 32);
        auto it = active.upper_bound(cursor);
        const auto *child = table.next(cursor);
        check(it == active.end() ? !child
                                 : child && child->pid == it->first && child->image == it->second &&
                                       cursor == it->first,
              "successor across generations");
    }
    u64 cursor = 0;
    for (const auto &[pid, image] : active) {
        const auto *child = table.next(cursor);
        check(child && child->pid == pid && child->image == image && cursor == pid &&
                  table.remove(pid).ordinary(),
              "enumeration during removal");
    }
    check(!table.next(cursor) && table.empty(), "incomplete task enumeration");
}

struct Simulation {
    const Catalog catalog = fixture();
    Lifecycle manager = simulation(catalog);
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

    u32 launch(const char *name, u64 pid) {
        auto i = action(Action::launch, name);
        manager.launched(i, pid, now);
        return i;
    }

    Status announce(u32 i, u64 pid) {
        return manager.ready(
            i, pid, now, [](Status) { return Status::ok; }, [] { return Status::ok; });
    }

    void ready(u32 i, u64 pid) {
        check(announce(i, pid) == Status::ok, "ready rejected");
        check(announce(i, pid) == Status::conflict, "duplicate ready");
    }

    Simulation() {
        serial = launch("serial", 1);
        tmp = action(Action::launch, "tmpfs");
        manager.launched(tmp, std::unexpected(Status::no_memory), now);
        action(Action::idle);
        ready(serial, 1);
        shell = launch("shell", 5);
        ready(shell, 5);
        check(manager.instance(tmp).last == Cause::launch && manager.delay(now) == 10,
              "allocation failure stalled the console or lost its retry");
        now += 10;
        launch("tmpfs", 2);
        action(Action::idle);
        check(announce(tmp, 42) == Status::conflict, "stale ready accepted");
        ready(tmp, 2);
        once = launch("once", 4);
        check(announce(once, 4) == Status::conflict, "oneshot claimed readiness");
        action(Action::idle);
        manager.exited(once, 4, false, 0, now);
        echo = launch("echo", 3);
        ready(echo, 3);
        action(Action::idle);
        check(manager.delay(now) == forever, "unnecessary wakeup");
        periodic = *catalog.find("recurring");
    }
};

constexpr abi::ReplyToken caller(u64 sequence) {
    return {(1ull << 40) | 9, sequence};
}

void allocation_failure() {
    const auto bytes = compile(source);
    for (usize granted = 0; granted < 5; ++granted) {
        budget = granted;
        const auto build = [&]() {
            auto catalog = load(bytes);
            if (!catalog)
                return catalog.error();
            auto lifecycle = Lifecycle::create(*catalog);
            if (!lifecycle)
                return lifecycle.error();
            auto pending = Controls::create(*lifecycle);
            return pending ? Status::ok : pending.error();
        };
        check(build() == Status::no_memory && !allocations, "partial graph retained storage");
    }
    budget = ~usize{};
}

void minimal_graph() {
    // Reverse declaration order exercises the graph independently of its
    // wire order. A failed serial launch must leave the shell blocked.
    const auto bytes = compile("[shell]\nimage=shell\nafter=serial\nrestart=always\n"
                               "[serial]\nimage=serial\nrestart=always\n");
    const auto graph = load(bytes);
    check(graph && graph->count() == 2, "console graph");
    auto manager = simulation(*graph);
    const auto shell = graph->shell(), serial = *graph->find("serial");
    auto action = [&](u64 now, Action expected, u32 target) {
        const auto work = manager.next(now);
        check(work.action == expected && work.index == target, "minimal console activation order");
    };
    action(0, Action::launch, serial);
    manager.launched(serial, std::unexpected(Status::no_memory), 0);
    check(manager.next(0).action == Action::idle && manager.delay(0) == 25 &&
              manager.blocked(shell),
          "allocation failure admitted shell");
    u64 pid = 1ull << 41;
    auto ready = [&](u64 now, u32 unit) {
        action(now, Action::launch, unit);
        manager.launched(unit, ++pid, now);
        check(manager.ready(
                  unit, pid, now, [](Status rc) { return rc; }, [] { return Status::ok; }) ==
                  Status::ok,
              "minimal console ready");
    };
    ready(25, serial);
    ready(25, shell);
    const auto first = pid;
    manager.exited(shell, first, true, 6, 35);
    check(manager.delay(35) == 25, "missing shell recovery delay");
    ready(60, shell);
    manager.exited(shell, first, true, 6, 61);
    check(manager.instance(shell).pid == pid, "old exit replaced shell");
    manager.shutdown();
    action(62, Action::notify, shell);
    check(manager.next(63).action == Action::idle, "serial stopped before shell");
    manager.exited(shell, pid, false, 0, 63);
    action(64, Action::notify, serial);
    manager.exited(serial, manager.instance(serial).pid, false, 0, 65);
    action(65, Action::power, 0);
}

void independent_units() {
    constexpr unsigned count = 97;
    std::string text = "[serial]\nimage=serial\n[shell]\nimage=shell\nafter=serial\n";
    for (unsigned i = 0; i < count; ++i)
        text += "[independent" + std::to_string(i) + "]\nimage=probe\n";
    const auto bytes = compile(text);
    const auto graph = load(bytes);
    check(bool(graph), "independent graph");
    auto manager = simulation(*graph);
    // Every independent service may start before serial becomes ready.
    for (u32 i = 0; i < graph->count(); ++i) {
        if (i == graph->shell())
            continue;
        const auto work = manager.next(0);
        check(work.action == Action::launch && work.index == i, "unexpected dependency");
        manager.launched(i, i + 10, 0);
    }
    check(manager.next(0).action == Action::idle && manager.delay(0) == 3000,
          "unsupported shell startup");
    // A shutdown while daemon starts are still pending must skip the shell.
    manager.shutdown();
    for (u32 i = graph->count(); i-- > 0;) {
        if (i == graph->shell())
            continue;
        const auto work = manager.next(10);
        check(work.action == Action::notify && work.index == i, "independent shutdown order");
        manager.exited(i, i + 10, false, 0, 10);
    }
    check(manager.next(10).action == Action::power, "incomplete independent shutdown");
}

void large_graph() {
    constexpr u32 levels = 2048, workers = 129;
    std::string text = "max_applications=7\n";
    std::string all;
    for (u32 i = 0; i < levels; ++i) {
        const auto name = "job" + std::to_string(i);
        const auto after = i + 1 < levels ? "job" + std::to_string(i + 1) : "serial";
        text += "[" + name + "]\nimage=probe\ntype=oneshot\nautostart=no\nafter=" + after + "\n";
        all += " " + name;
    }
    text += "[collector]\nimage=probe\ntype=oneshot\nafter=" + all +
            "\n[shell]\nimage=shell\nafter=serial\n[serial]\nimage=serial\n";
    for (u32 i = 0; i < workers; ++i)
        text += "[worker" + std::to_string(i) + "]\nimage=probe\nautostart=no\n";
    const auto bytes = compile(text);
    const auto catalog = load(bytes);
    check(catalog && catalog->count() == levels + 3 + workers && catalog->application_limit() == 7,
          "service count and quota");
    auto manager = simulation(*catalog);
    auto controls = Controls::create(manager);
    check(bool(controls), "large graph control storage");
    const u32 serial = *catalog->find("serial"), shell = *catalog->find("shell");
    constexpr u64 now = 100;
    auto pid = [](u32 i) { return (1ull << 42) + i + 1; };
    auto launch = [&](u32 i) {
        const auto work = manager.next(now);
        check(work.action == Action::launch && work.index == i, "topological launch");
        manager.launched(i, pid(i), now);
    };
    auto ready = [&](u32 i) {
        check(manager.ready(
                  i, pid(i), now, [](Status rc) { return rc; }, [] { return Status::ok; }) ==
                  Status::ok,
              "publish ready");
    };
    launch(serial);
    check(manager.next(now).action == Action::idle && manager.delay(now) == 3000,
          "blocked graph advanced before serial");
    ready(serial);
    for (u32 i = levels; i-- > 0;) {
        check(manager.blocked(levels), "fan-in released too soon");
        launch(i);
        manager.exited(i, pid(i), false, 0, now);
    }
    check(!manager.blocked(levels), "lost final dependency");
    launch(levels);
    manager.exited(levels, pid(levels), false, 0, now);
    launch(shell);
    ready(shell);
    check(manager.next(now).action == Action::idle && manager.delay(now) == forever,
          "unexpected work after graph completion");

    // Remove alternating live controls in place, then cancel the rest.
    const u32 first = levels + 3;
    for (u32 i = first; i < catalog->count(); ++i) {
        abi::Event request{};
        request.kind = abi::Kind::request;
        request.message.op = u32(ManagerOp::unit_start);
        request.origin = caller(i).origin;
        request.correlation = caller(i).value;
        auto cancel = [](abi::ReplyToken) { check(false, "displaced active command"); };
        check(controls->submit(i, request, now, cancel) == Status::ok &&
                  controls->submit(i, request, now, cancel) == Status::busy,
              "duplicate active control");
        launch(i);
        if (i % 2)
            ready(i);
    }
    u32 replies = 0;
    const auto delay = controls->poll(now, [&](abi::ReplyToken token, Status rc, u32 i) {
        check(token == caller(i) && i % 2 && rc == Status::ok, "wrong pending control removed");
        ++replies;
    });
    check(delay == 15000 && replies == (workers + 1) / 2, "lost active controls");
    controls->clear([&](abi::ReplyToken token) {
        check(token == caller(token.value) && !(token.value % 2), "cancelled completed control");
        ++replies;
    });
    check(replies == workers, "not all control credits returned");
    manager.shutdown();
    auto stop = [&](u32 i) {
        auto work = manager.next(now);
        check(work.action == Action::notify && work.index == i &&
                  manager.next(now).action == Action::idle,
              "wrong shutdown order");
        manager.exited(i, pid(i), false, 0, now);
    };
    for (u32 i = catalog->count(); i-- > first;)
        stop(i);
    stop(shell);
    stop(serial);
    check(manager.next(now).action == Action::power, "incomplete graph shutdown");
}

void foreground() {
    static_assert(u32(ManagerOp::interrupt) == 29);
    Simulation s;
    constexpr u64 shell = 5, successor = (1ull << 32) | 5, background = 17;
    constexpr auto control = u32(Badge::control);
    check(can_control(s.manager, shell, control) && !can_control(s.manager, successor, control) &&
              !can_control(s.manager, shell, u32(Badge::lifecycle)),
          "control grant or shell generation");

    Foreground jobs;
    u32 launches = 0;
    u64 stopped = 0;
    auto launch = [&]() -> Result<u64> { return 100 + ++launches; };
    auto stop = [&](u64 pid) {
        stopped = pid;
        return Status::ok;
    };
    check(jobs.run({shell, {}}, {0}, caller(1), launch) == Status::invalid,
          "accepted zero job number");
    check(jobs.run({shell, {}}, {1}, caller(1),
                   []() -> Result<u64> { return std::unexpected(Status::no_memory); }) ==
                  Status::no_memory &&
              jobs.run({shell, {}}, {1}, caller(2), launch) == Status::conflict,
          "reused failed job number");
    check(jobs.run({shell, {}}, {2}, caller(3), launch) == Status::ok &&
              jobs.run({shell, {}}, {3}, caller(4), launch) == Status::busy && launches == 1,
          "multiple foreground children");
    check(jobs.interrupt({successor, {}}, {2}, stop) == Status::denied &&
              jobs.interrupt({shell, {}}, {3}, stop) == Status::missing &&
              jobs.interrupt({shell, {}}, {background}, stop) == Status::missing && !stopped &&
              !jobs.exited(background),
          "stale interrupt or background exit affected the foreground");
    check(jobs.exited(101) == caller(3) &&
              jobs.interrupt({shell, {}}, {2}, stop) == Status::missing && !jobs.exited(101) &&
              !stopped,
          "natural exit lost or duplicated the run reply");

    constexpr JobId large{(1ull << 40) + 2};
    check(jobs.run({shell, {}}, large, caller(5), launch) == Status::ok &&
              jobs.interrupt({shell, {}}, {2}, stop) == Status::missing &&
              jobs.interrupt({shell, {}}, large, stop) == Status::ok && stopped == 102 &&
              jobs.interrupt({shell, {}}, large, stop) == Status::missing &&
              jobs.exited(102) == caller(5),
          "interrupt selected the wrong job or completed run early");
    check(jobs.run({shell, {}}, {large.value + 1}, caller(6), launch) == Status::ok &&
              jobs.interrupt({shell, {}}, {large.value + 1}, [](u32) { return Status::missing; }) ==
                  Status::missing &&
              jobs.exited(103) == caller(6),
          "child exited before stop but its exit event was still pending");
    check(jobs.run({shell, {}}, {forever}, caller(7), launch) == Status::ok, "final launch");
    jobs.detach(successor, stop);
    check(stopped == 102, "stale shell detached job");
    jobs.detach(shell, stop);
    check(stopped == 104, "shell loss failed to detach its foreground application");
    s.manager.exited(s.shell, shell, true, 6, s.now);
    check(!can_control(s.manager, shell, control), "old shell controls recovery");
    s.now += 25;
    s.launch("shell", successor);
    check(!can_control(s.manager, successor, control), "unready shell admitted");
    s.ready(s.shell, successor);
    check(can_control(s.manager, successor, control) &&
              jobs.run({successor, {}}, {1}, caller(8), launch) == Status::busy && launches == 4 &&
              !jobs.exited(104) &&
              jobs.run({successor, {}}, {2}, caller(9), launch) == Status::ok &&
              jobs.interrupt({shell, {}}, {2}, stop) == Status::denied && !jobs.exited(104) &&
              jobs.exited(105) == caller(9),
          "stale foreground result reached the replacement shell");
    s.manager.shutdown();
    check(!can_control(s.manager, successor, control), "control after shutdown");
}

void controls() {
    Simulation s;
    auto controls = Controls::create(s.manager);
    check(controls.has_value(), "control allocation");
    auto &pending = *controls;
    auto &m = s.manager;
    abi::ReplyToken displaced{};
    auto submit = [&](u32 i, ManagerOp op, u64 token, u64 previous = 0) {
        abi::Event event{};
        event.kind = abi::Kind::request;
        event.origin = caller(token).origin;
        event.correlation = caller(token).value;
        event.message.op = u32(op);
        event.message.args[0] = previous;
        return pending.submit(i, event, s.now, [&](abi::ReplyToken prior) {
            check(!displaced, "displaced another waiter");
            displaced = prior;
        });
    };
    auto none = [](abi::ReplyToken, Status, u32) { throw std::runtime_error("unexpected reply"); };
    auto expect = [&](u64 token, Status result, u32 unit) {
        bool replied = false;
        auto finish = [&](abi::ReplyToken t, Status rc, u32 i) {
            check(!replied && t == caller(token) && rc == result && i == unit,
                  "wrong control result");
            replied = true;
        };
        check(pending.poll(s.now, finish) == forever && replied &&
                  pending.poll(s.now, none) == forever,
              "unterminated or duplicate control");
    };
    check(submit(s.tmp, ManagerOp::wait_ready, 1) == Status::ok, "current instance wait");
    expect(1, Status::ok, s.tmp);
    check(submit(s.tmp, ManagerOp::wait_ready, 2, (1ull << 32) | 2) == Status::ok,
          "wide previous process");
    expect(2, Status::ok, s.tmp);
    check(submit(s.tmp, ManagerOp::wait_ready, 1, 1ull << 63) == Status::invalid &&
              submit(s.serial, ManagerOp::unit_stop, 2) == Status::denied &&
              pending.poll(s.now, none) == forever,
          "invalid request retained a waiter");

    check(submit(s.tmp, ManagerOp::wait_ready, 3, 2) == Status::ok &&
              submit(s.tmp, ManagerOp::unit_stop, 4) == Status::busy &&
              pending.poll(s.now, none) == 15000,
          "replacement admitted a second request");
    m.exited(s.tmp, 2, true, 6, s.now);
    check(m.delay(s.now) == 20, "readiness erased the previous launch failure");
    s.now += 20;
    s.launch("tmpfs", 7);
    check(submit(s.tmp, ManagerOp::wait_ready, 11, 7) == Status::busy && !displaced &&
              submit(s.tmp, ManagerOp::wait_ready, 12, 2) == Status::ok && displaced == caller(3) &&
              pending.poll(s.now, none) == 14980,
          "readiness resubscription lost its deadline");
    s.ready(s.tmp, 7);
    expect(12, Status::ok, s.tmp);
    check(!unit_row(m, (1ull << 32) + s.tmp, s.now).length, "truncated service cursor");
    const auto row = unit_row(m, s.tmp, s.now);
    check(row.args[0] == 7 && row.op == s.tmp + 1 &&
              equal(row.text, "tmpfs  service  running  last=fault vector=6"),
          "wrong replacement status");

    check(submit(s.periodic, ManagerOp::unit_start, 5) == Status::ok, "start periodic control");
    s.launch("recurring", 8);
    check(pending.poll(s.now, none) == 15000, "job replied before completion");
    m.exited(s.periodic, 8, false, 0, s.now);
    expect(5, Status::ok, s.periodic);
    check(submit(s.periodic, ManagerOp::unit_stop, 6) == Status::ok, "stop periodic control");
    expect(6, Status::ok, s.periodic);

    s.now = forever - 20;
    check(submit(s.tmp, ManagerOp::wait_ready, 7, 7) == Status::ok, "wrap test start");
    s.now += 14999;
    check(pending.poll(s.now, none) == 1, "premature control timeout across wrap");
    ++s.now;
    expect(7, Status::timeout, s.tmp);
    check(m.satisfied(s.tmp), "timed out wait changed service state");

    check(submit(s.tmp, ManagerOp::wait_ready, 8, 7) == Status::ok &&
              submit(s.echo, ManagerOp::wait_ready, 9, 3) == Status::ok,
          "independent waits");
    u32 cancelled = 0;
    pending.clear([&](abi::ReplyToken token) {
        check(token == caller(token.value), "cancelled another thread's request");
        cancelled |= 1u << token.value;
    });
    check(cancelled == ((1u << 8) | (1u << 9)) && pending.poll(s.now, none) == forever,
          "leaked shell control replies");
    check(submit(s.tmp, ManagerOp::wait_ready, 10, 7) == Status::ok,
          "new shell blocked by stale waiter");
    m.command(s.tmp, Command::stop, s.now);
    s.action(Action::notify, "tmpfs");
    m.exited(s.tmp, 7, false, 0, s.now);
    expect(10, Status::unavailable, s.tmp);
    m.shutdown();
    check(submit(s.tmp, ManagerOp::unit_start, 11) == Status::conflict,
          "queued control during shutdown");
}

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
    check(s.announce(s.tmp, 8) == Status::conflict, "late readiness");
    s.action(Action::notify, "tmpfs");
    m.exited(s.tmp, 8, false, 0, s.now);
    check(m.instance(s.tmp).last == Cause::start_timeout, "startup timeout lost");
    check(m.delay(s.now) == 10, "first backoff");
    s.now += 10;
    auto i = s.action(Action::launch, "tmpfs");
    m.launched(i, std::unexpected(Status::limit), s.now);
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

static void civil_time() {
    using namespace xc;
    const rtc::Sample midnight{0, 0x20, 0, 0x02, 0x29, 0x12, 0, 0};
    auto noon = midnight;
    noon.hour = 0x92;
    const auto epoch = 951782400ull * calendar::nanoseconds;
    check(midnight.decode() == epoch && noon.decode() == epoch + 43200 * calendar::nanoseconds,
          "12-hour leap date");
    const rtc::Sample binary{6, 20, 0, 2, 29, 0, 0, 0};
    check(binary.decode() == epoch, "binary RTC");
    auto broken = midnight;
    broken.century = 0x21;
    check(!broken.decode(), "invalid leap date");
    broken = midnight;
    broken.minute = 0x2f;
    check(!broken.decode(), "invalid BCD");
    unsigned reads{};
    auto sample = rtc::sample([&](unsigned reg) -> u8 {
        if (reg == 0x0d)
            return 0x80;
        return reg == 0x00 ? ++reads : 0;
    });
    check(sample == std::unexpected(Status::busy), "sample crossed an RTC update");
    check(rtc::sample([](unsigned) -> u8 { return 0x80; }) == std::unexpected(Status::busy),
          "accepted an updating RTC");
    services::civil::Clock clock{};
    auto now = [] { return 101ull; };
    check(!clock.ready() && !clock.read(now) && clock.publish(0, 100) == Status::ok &&
              clock.read(now) == 1 && clock.publish(UINT64_MAX, 100) == Status::too_large &&
              clock.read(now) == 1,
          "torn or lost civil time after a rejected step");
    // Exercise a complete Gregorian cycle on both sides of the Unix epoch.
    for (i64 day = -73048; day < 73049; ++day) {
        const auto instant = day * calendar::seconds_per_day + 85263;
        const auto date = calendar::split(instant);
        check(date.valid() && date.seconds() == instant, "Gregorian date did not round trip");
    }
}

int main() try {
    civil_time();
    parsing();
    readiness();
    children();
    check(!allocations, "child table leaked after failed launch or destruction");
    allocation_failure();
    minimal_graph();
    independent_units();
    large_graph();
    check(!allocations, "service storage leak");
    check_recovery(fixture());
    foreground();
    controls();
    timing();
    stop();
    check(!allocations, "service shutdown leak");
    std::cout << "service manifest and lifecycle checks passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << "service check failed: " << error.what() << '\n';
    return 1;
}
