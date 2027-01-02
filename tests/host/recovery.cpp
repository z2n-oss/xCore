#include "init/ledger.hpp"
#include "supervisor/foreground.hpp"
#include "supervisor/lifecycle.hpp"
#include <stdexcept>
#include <vector>

namespace {
using namespace supervision;

void check(bool ok, const char *reason) {
    if (!ok)
        throw std::runtime_error(reason);
}

struct Lost {};

void receipts() {
    using namespace custody;
    Ledger ledger;
    Delivery page;
    constexpr u64 base = 1ull << 42;
    constexpr auto count = Delivery::capacity + 1;
    for (u64 i = 0; i < count; ++i) {
        abi::Event event{};
        event.kind = Kind::forked;
        event.source = base + i;
        event.message.args[0] = i + 9;
        check(ledger.record(event), "fork registration");
        event.kind = Kind::exited;
        event.message.args[0] = i + 1;
        check(ledger.record(event), "queued exit");
    }
    ledger.offer(page);
    check(page.limit() == Delivery::capacity && !ledger.acknowledge(page.limit() + 1),
          "acknowledged an unsent receipt");
    // Lose the manager after a partial page, between a fork and its exit.
    page.commit(3);
    check(ledger.acknowledge(page.cursor()) && !ledger.acknowledge(2), "cursor rollback");
    Census restored;
    check(restored.decode(ledger.census(0, 1)) && restored.count == 1 &&
              restored.items[0].pid == base + 1 && restored.items[0].label == 10,
          "census lost or redelivered a fork");
    while (ledger.pending()) {
        ledger.offer(page);
        const auto first = page.cursor();
        for (u64 i = first; i < page.limit(); ++i) {
            const auto &item = page.items[i - first];
            check(item.pid == base + i / 2 && item.label == 9 + i / 2 &&
                      (i % 2 ? item.kind == Kind::exited && item.args[0] == 1 + i / 2
                             : item.kind == Kind::forked),
                  "reordered or damaged receipt");
            page.commit(i + 1);
        }
        check(ledger.acknowledge(page.cursor()), "acknowledgement failed");
    }
    check(page.cursor() == 2 * count && !ledger.census(0, 1).length, "ledger did not drain");
}

void interrupted_detach() {
    u64 head{};
    History<Job> row;
    try {
        Journal jobs(head, &row);
        Foreground first(&jobs);
        check(first.run({9, {}}, {1}, {1, 2}, []() -> Result<u64> { return 18; }) == Status::ok,
              "start before shell exit");
        first.detach(9, [](u64) { throw Lost{}; });
        check(false, "missing stop");
    } catch (Lost) {
    }
    Journal jobs(head, &row);
    Foreground next(&jobs);
    next.adopt(18);
    u64 stopped{};
    next.reconcile([&](u64 pid) { stopped = pid; });
    auto start = []() -> Result<u64> { return 19; };
    check(stopped == 18 && next.run({10, {}}, {1}, {3, 4}, start) == Status::busy &&
              !next.exited(18) && next.run({10, {}}, {2}, {5, 6}, start) == Status::ok &&
              next.exited(19) == abi::ReplyToken{5, 6},
          "detached child crossed shell generations");
}

void adoption() {
    u64 head{};
    History<Job> row;
    constexpr JobId job{(1ull << 35) | 5};
    constexpr JobOwner shell{(1ull << 44) + 9, {(1ull << 50) + 10}};
    constexpr JobOwner switched{shell.shell, {shell.subject.revision + 1}};
    try {
        Journal jobs(head, &row);
        Foreground first(&jobs);
        (void)first.run(shell, job, {1, 2}, []() -> Result<u64> { throw Lost{}; });
        check(false, "launch did not start");
    } catch (Lost) {
    }
    {
        Journal jobs(head, &row);
        Foreground next(&jobs);
        next.adopt(18);
        next.reconcile([](u64) { check(false, "killed an adopted job"); });
        const abi::ReplyToken token{3, 4};
        next.attach(shell, job, token, [](abi::ReplyToken, Status, const abi::Message &) {
            check(false, "active foreground returned early");
        });
        bool rejected{};
        next.attach(switched, job, {9, 10}, [&](abi::ReplyToken, Status rc, const abi::Message &) {
            rejected = rc == Status::cancelled;
        });
        check(rejected &&
                  next.interrupt(switched, job, [](u64) { return Status::ok; }) == Status::denied &&
                  next.run(switched, {job.value + 1}, {10, 11},
                           []() -> Result<u64> { return 99; }) == Status::denied,
              "changed revision acquired an active job");
        bool replaced{};
        const abi::ReplyToken replacement{7, 8};
        next.attach(shell, job, replacement,
                    [&](abi::ReplyToken old, Status rc, const abi::Message &) {
                        replaced = old == token && rc == Status::cancelled;
                    });
        check(replaced, "old job subscription was not withdrawn");
        abi::Message fault{};
        fault.args[2] = 44;
        fault.op = 14;
        check(next.exited(18, Status::fault, fault) == replacement,
              "reply belongs to dead receiver");
    }
    Journal jobs(head, &row);
    Foreground last(&jobs);
    bool hidden{};
    last.attach(switched, job, {9, 10}, [&](abi::ReplyToken, Status rc, const abi::Message &) {
        hidden = rc == Status::cancelled;
    });
    check(hidden, "changed revision observed a prior result");
    bool recovered{};
    last.attach(shell, job, {5, 6},
                [&](abi::ReplyToken token, Status status, const abi::Message &m) {
                    recovered = token == abi::ReplyToken{5, 6} && status == Status::fault &&
                                m.op == 14 && m.args[2] == 44;
                });
    check(recovered &&
              last.run(shell, job, {7, 8}, []() -> Result<u64> { return 99; }) == Status::conflict,
          "lost terminal result or replayed a completed job");
}
} // namespace

void check_recovery(const supervision::Catalog &config) {
    receipts();
    adoption();
    interrupted_detach();
    u64 head{};
    std::vector<History<UnitState>> rows(config.count());
    const auto terminal = *config.find("serial");
    try {
        Journal units(head, rows.data());
        auto first = Lifecycle::create(config, &units);
        check(first && first->next(1).index == terminal, "initial authority");
        first->launched(terminal, 33, 1);
        (void)first->ready(
            terminal, 33, 2, [](Status) -> Status { throw Lost{}; }, [] { return Status::ok; });
        check(false, "did not reach publication");
    } catch (Lost) {
    }
    // These row writes belong to a later, uncommitted revision.
    Journal torn(head, rows.data());
    torn.stage(terminal, {.pid = 34});
    torn.stage(config.shell(), {.pid = 55});
    Journal units(head, rows.data());
    auto next = Lifecycle::create(config, &units);
    check(next && next->instance(terminal).pid == 33 && next->blocked(config.shell()),
          "torn graph revision");
    next->reconcile(
        terminal, [](u64 pid) { return pid == 33 ? Status::ok : Status::missing; },
        [](u64) { check(false, "killed publishing service"); });
    Journal again(head, rows.data());
    auto last = Lifecycle::create(config, &again);
    check(last && !last->blocked(config.shell()) && !last->instance(config.shell()).pid &&
              last->satisfied(terminal),
          "incomplete or duplicate publication");
}
