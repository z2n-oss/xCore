#include "async.hpp"
#include <deque>
#include <thread>

namespace {
using namespace scripted;
using async::Finish;
using async::Task;
using Work = Task<Result<int>>;

struct Loop {
    static constexpr u64 origin = 39;
    std::deque<Event> arrivals;
    u64 sequence{}, submitted{};
    Ticket withdrawn{};
    unsigned cancelled{}, waits{}, grants{};
    bool full{}, expire{}, late{};

    Result<Ticket> post(RequestTarget target, u64 cookie, const Message &m, Handle memory,
                        Rights rights) {
        check(target.consent == abi::Consent::none, "unexpected delegation");
        check(target.port.value == 11 && cookie == 0 && m.op == 123, "wrong submission");
        if (memory) {
            check(memory.value == 88 && rights == Rights::read, "bad grant");
            ++grants;
        }
        if (full)
            return std::unexpected(Status::busy);
        if (sequence == ~u64{})
            return std::unexpected(Status::limit);
        return Ticket{++sequence, origin};
    }

    void answer(u64 id, Status status = Status::ok, u64 thread = origin) {
        auto &event = arrivals.emplace_back();
        event.correlation = id;
        event.status = status;
        event.kind = Kind::response;
        event.origin = thread;
        event.message.args[0] = id + 7;
    }

    Status cancel(Ticket ticket) {
        check(ticket.origin == origin && ticket.sequence <= sequence, "wrong cancellation");
        ++cancelled;
        if (ticket.sequence > submitted) {
            withdrawn = ticket;
            return Status::ok;
        }
        for (const auto &event : arrivals)
            if (event.ticket() == ticket)
                return Status::missing;
        answer(ticket.sequence, Status::cancelled);
        return Status::ok;
    }

    Status flush() {
        submitted = sequence;
        if (withdrawn)
            answer(std::exchange(withdrawn, {}).sequence, Status::cancelled);
        return Status::ok;
    }

    bool try_pop(Event &event) {
        if (arrivals.empty())
            return false;
        event = arrivals.front();
        arrivals.pop_front();
        return true;
    }

    Status wait_until(Event &event, Deadline until) {
        ++waits;
        check(waits < 100, "no progress");
        flush();
        if (std::exchange(expire, false) || arrivals.empty()) {
            advance(until);
            return Status::timeout;
        }
        if (std::exchange(late, false))
            advance(until);
        check(try_pop(event), "missing event");
        return Status::ok;
    }
};

using Driver = async::Executor<Loop>;

Status reject(const Event &, UniqueHandle) {
    return Status::invalid;
}

Work request(Driver &exec, Deadline until = {}) {
    Message m{};
    m.op = 123;
    auto status = co_await exec.exchange(Handle{11}, m, until, {88});
    if (status != Status::ok)
        co_return std::unexpected(status);
    co_return int(m.args[0]);
}

Work number(int n) {
    co_return n;
}

Work nested(Driver &exec, unsigned remaining) {
    if (!remaining)
        co_return co_await request(exec);
    co_return co_await nested(exec, remaining - 1);
}

Work pairs(Driver &exec) {
    auto [x, y] = co_await async::join(request(exec), request(exec));
    if (!x || !y)
        co_return std::unexpected(!x ? x.error() : y.error());
    co_return *x * 100 + *y;
}

void dispatch() {
    Loop loop;
    Driver exec(loop);
    unsigned unrelated = 0;
    auto route = [&](const Event &event, UniqueHandle grant) {
        if (event.kind == Kind::request) {
            check(!event.memory && grant.release().value == 13, "unowned incoming handle");
        } else {
            check(event.ticket() == Ticket{1, 40} && !grant, "foreign reply");
        }
        ++unrelated;
        return Status::ok;
    };
    loop.arrivals.emplace_back().memory = {13};
    loop.answer(1, Status::ok, 40);
    loop.answer(2);
    loop.answer(1);
    auto result = exec.run<3, 1024>([&] { return pairs(exec); }, route);
    check(result == 809 && unrelated == 2 && loop.arrivals.empty() && loop.grants == 2,
          "tickets collided or event lost");

    loop.answer(3, Status::peer_closed);
    auto closed = exec.run<8, 1024>([&] { return nested(exec, 5); }, reject);
    check(!closed && closed.error() == Status::peer_closed, "nested peer loss");
    loop.full = true;
    auto busy = exec.run<1, 1024>([&] { return request(exec); }, reject);
    check(!busy && busy.error() == Status::busy && loop.sequence == 3, "ring pressure");
    loop.full = false;
    loop.sequence = ~u64{} - 1;
    loop.answer(~u64{});
    auto exhausted = exec.run<3, 1024>([&] { return pairs(exec); }, reject);
    check(!exhausted && exhausted.error() == Status::limit && loop.arrivals.empty(),
          "wrapped sequence or discarded accepted request");
}

struct Stamp {
    int *count;

    explicit Stamp(int &live) : count(&live) { ++live; }

    Stamp(Stamp &&from) noexcept : count(std::exchange(from.count, nullptr)) {}

    ~Stamp() {
        if (count)
            --*count;
    }
};

Work measured(Stamp) {
    co_return 4;
}

Work reuse(Driver &exec, int &live) {
    {
        auto unused = measured(Stamp{live});
        check(live == 1, "parameter did not move into frame");
    }
    const auto inner = exec.run<1, 512>([] { return number(6); }, reject);
    check(!inner && inner.error() == Status::busy && !live, "nested binding or stale frame");
    for (int n = 0; n < 128; ++n) {
        auto child = measured(Stamp{live});
        auto value = co_await std::move(child);
        check(value == 4 && !live, "frame was not reclaimed");
    }
    co_return 0;
}

Work race(Driver &exec, bool delayed) {
    if (delayed) {
        auto [left, right] = co_await async::join(request(exec), nested(exec, 2), Finish::first);
        check(left == 8 && !right && right.error() == Status::cancelled, "nested loser");
    } else {
        auto [left, right] = co_await async::join(request(exec), number(9), Finish::first);
        check(!left && left.error() == Status::cancelled && right == 9, "withdrawn loser");
    }
    co_return 0;
}

Work aligned(Driver &exec) {
    alignas(128) Message m{};
    m.op = 123;
    auto rc = co_await exec.exchange(Handle{11}, m);
    co_return rc == Status::ok ? int(m.args[0]) : 0;
}

void lifetimes() {
    Loop loop;
    Driver exec(loop);
    int live = 0;
    auto result = exec.run<2, 1024>([&] { return reuse(exec, live); }, reject);
    check(result == 0 && !live, "bad move lifetime");
    auto empty = exec.run<1, 64>([&] { return request(exec); }, reject);
    check(!empty && empty.error() == Status::no_memory, "oversize frame accepted");
    auto short_group = exec.run<2, 1024>([&] { return pairs(exec); }, reject);
    check(!short_group && short_group.error() == Status::no_memory && !loop.sequence && !loop.waits,
          "partial admission");
    auto alignment = exec.run<1, 1024>([&] { return aligned(exec); }, reject);
    check(!alignment && alignment.error() == Status::no_memory && !loop.sequence,
          "overaligned frame admitted");
    auto depth = exec.run<4, 1024>([&] { return nested(exec, 5); }, reject);
    check(!depth && depth.error() == Status::no_memory && !loop.sequence, "depth bound");
    auto immediate = exec.run<3, 1024>([&] { return race(exec, false); }, reject);
    check(immediate == 0 && loop.sequence == 1 && loop.submitted == 1 && loop.cancelled == 1 &&
              !loop.withdrawn && loop.arrivals.empty(),
          "withdrawal not flushed");
    loop = {};
    loop.answer(1);
    auto after = exec.run<6, 1024>([&] { return race(exec, true); }, reject);
    check(after == 0 && loop.arrivals.empty(), "nested cancellation leaked");
}

Work timer(Driver &exec) {
    auto rc = co_await exec.sleep_until(Deadline::after(3));
    if (rc != Status::ok)
        co_return std::unexpected(rc);
    co_return int(clock_ms());
}

void deadlines() {
    Loop loop;
    Driver exec(loop);
    auto submit = [&] { return request(exec); };
    auto past = exec.run<1, 1024>(submit, reject, Deadline::at_ns(0));
    check(!past && past.error() == Status::timeout && !loop.sequence, "expired scope admitted");
    auto expired = exec.run<1, 1024>([&] { return request(exec, Deadline::at_ns(0)); }, reject);
    check(!expired && expired.error() == Status::timeout && !loop.sequence, "expired op admitted");
    const auto start = clock_ms();
    check(exec.run<1, 1024>([&] { return timer(exec); }, reject) == int(start + 3), "early timer");
    loop.answer(1);
    loop.expire = true;
    auto late = exec.run<1, 1024>([&] { return request(exec, Deadline::after(5)); }, reject);
    check(!late && late.error() == Status::timeout && loop.cancelled == 1 &&
              loop.arrivals.empty() && clock_ms() == start + 8,
          "late response leaked");
    auto scope = exec.run<3, 1024>([&] { return pairs(exec); }, reject, Deadline::after(2));
    check(!scope && scope.error() == Status::timeout && loop.cancelled == 3 &&
              loop.arrivals.empty(),
          "scope timeout did not drain");
    loop.arrivals.emplace_back().kind = Kind::notification;
    auto stopped =
        exec.run<1, 1024>(submit, [](const Event &, UniqueHandle) { return Status::cancelled; });
    check(!stopped && stopped.error() == Status::cancelled && loop.cancelled == 4 &&
              loop.arrivals.empty(),
          "external cancellation");
    loop.answer(5);
    check(exec.run<1, 1024>(submit, reject) == 12 && !async::detail::active,
          "stale reply or binding");
    loop.answer(6);
    loop.late = true;
    auto boundary = exec.run<1, 1024>([&] { return request(exec, Deadline::after(2)); }, reject);
    check(!boundary && boundary.error() == Status::timeout && loop.cancelled == 4 &&
              loop.arrivals.empty(),
          "late CQ completion at the deadline");
}
} // namespace

int main() {
    std::thread peer(lifetimes);
    dispatch();
    deadlines();
    peer.join();
    std::puts("Bounded tasks, ticket dispatch, cancellation and deadline drain passed");
}
