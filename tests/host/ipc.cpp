#include "device/device.hpp"
#include "diag/stats.hpp"
#include "ipc/port.hpp"
#include "ipc/route.hpp"
#include "fixture_process.hpp"
#include "task/syscall.hpp"
#include "task/thread.hpp"
#include <xc/memory.hpp>
#include "../../user/services/service_loop.hpp"
#include <xc/events.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <latch>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <optional>
#include <span>
#include <source_location>
#include <utility>

namespace {
using namespace kernel;
using namespace xc::abi;

static_assert(EventWait{EnterMode::wait, 0}.decide(true, true) == EventAction::complete);
static_assert(EventWait{EnterMode::wait, forever}.decide(false, true) == EventAction::busy);
static_assert(EventWait{EnterMode::wait, 0}.decide(false) == EventAction::timeout);
static_assert(EventWait{EnterMode::flush, 1}.decide(false) == EventAction::complete);
static_assert(EventWait{EnterMode::wait, 1}.decide(false) == EventAction::block);

static_assert([] {
    constexpr HandleInfo sample{
        {Object::interrupt, 0xfedcba98, 0x89abcdef}, Rights::use | Rights::transfer, 0xf0004321};
    const auto decoded =
        HandleInfo::from_registers(sample.resource.kind, sample.attributes(), sample.range());
    return sample.attributes() == 0xf000432100000024 && sample.range() == 0x89abcdeffedcba98 &&
           decoded.badge == sample.badge && decoded.rights == sample.rights &&
           decoded.resource.kind == sample.resource.kind &&
           decoded.resource.first == sample.resource.first &&
           decoded.resource.count == sample.resource.count;
}());

void require(bool ok, const char *why,
             std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::fprintf(stderr, "IPC check failed at line %u: %s\n", where.line(), why);
        std::abort();
    }
}

alignas(page_size) u8 pages[64][page_size];
Slots<64> frames;
std::mutex frame_lock;
thread_local InitialOwners frame_owners{Owner{}};
unsigned allocated;
constexpr unsigned fixture_threads = 131;
u64 waits[fixture_threads];
std::latch mapping_pinned(1), resume_mapping(1);
std::atomic<unsigned> metadata_pages{};
thread_local unsigned remaining_pages = ~0u;
constexpr unsigned fixture_cpus = 8;
thread_local const char *forbidden_wait;

// Only observe known owners in fixtures without competing frame users.
// Unrelated gates can remain held throughout allocation and reclaim.
auto watch_frames(InitialOwners owners) {
    const auto previous = std::exchange(frame_owners, owners);
    return ScopeExit{[previous] { frame_owners = previous; }};
}
} // namespace

// Run the real rings, capability table and region allocator on the host.
// The host supplies a bounded set of frames and explicit wakeups.
namespace kernel {
using namespace xc::abi;
thread_local unsigned host_cpu;
thread_local std::latch *on_wait;
Thread threads[fixture_threads]{};
ThreadCell cells[fixture_threads]{};

ThreadCell *thread_cell(u32 i) {
    return i < fixture_threads ? &cells[i] : nullptr;
}

void task_wait() {
    if (forbidden_wait)
        panic(forbidden_wait);
    if (auto *waiter = std::exchange(on_wait, nullptr))
        waiter->count_down();
}

unsigned arch::cpu() {
    return host_cpu;
}

[[noreturn]] void panic(const char *reason) {
    std::fprintf(stderr, "kernel panic: %s\n", reason);
    std::abort();
}

namespace vm {
void check_frame_owners() {
    for (auto owner : {frame_owners.caller, frame_owners.peer})
        require(!owner.gate || !owner.gate->access.busy(), "frame operation under a process gate");
}

void Residency::revoke() {
    require(!readers(), "unexpected resident during host device revocation");
}

// Registry pages form a leaf allocation domain.
u64 metadata_frame() {
    if (!remaining_pages)
        return 0;
    if (remaining_pages != ~0u)
        --remaining_pages;
    auto *page = std::aligned_alloc(page_size, page_size);
    require(page != nullptr, "host metadata allocation");
    ++metadata_pages;
    memset(page, 0, page_size);
    return reinterpret_cast<u64>(page) - boot::direct_base;
}

void release_metadata(u64 pa) {
    require(metadata_pages.fetch_sub(1) != 0, "unowned metadata page");
    std::free(direct(pa));
}

u64 allocate() {
    std::lock_guard guard(frame_lock);
    check_frame_owners();
    const auto slot = frames.take();
    require(slot < 64, "unexpected host memory exhaustion");
    ++allocated;
    memset(pages[slot], 0, page_size);
    return reinterpret_cast<u64>(pages[slot]) - boot::direct_base;
}

void FrameBatch::flush() {
    for (unsigned i = 0; i < count_; ++i)
        release(frames_[i]);
    count_ = 0;
}

void release(u64 pa) {
    std::lock_guard guard(frame_lock);
    check_frame_owners();
    const auto offset = reinterpret_cast<u64>(direct(pa)) - reinterpret_cast<u64>(pages);
    require(allocated && offset < sizeof(pages) && offset % page_size == 0 &&
                frames.give(offset / page_size),
            "foreign or duplicate frame release");
    --allocated;
}

bool under_pressure() {
    return false;
}

void Space::destroy() {
    require(!root(), "unexpected address space");
}

void PageTable::destroy() {
    panic("unexpected host page table");
}

Result<u64> Space::map(const MapRequest &, RegionRef pin, Access maximum) {
    require(pin && maximum == Access::read_write, "mapping rights snapshot");
    mapping_pinned.count_down();
    resume_mapping.wait();
    return pin->length;
}
} // namespace vm

void check_devices(unsigned &budget, const std::atomic<unsigned> &pages);

bool take_lifecycle(Event &) {
    return false;
}

void Thread::block(Phase reason, u64 timeout, u8) {
    require(reason == Phase::event && phase == Phase::scheduled && timeout, "invalid event wait");
    phase = reason;
    waits[this - threads] = timeout;
    if (wait_queue)
        wait_queue->push(*this);
}

void Thread::detach() {
    waits[this - threads] = 0;
    if (wait_queue) {
        wait_queue->erase(*this);
        wait_queue = nullptr;
    }
}

void Thread::unblock(i64 value) {
    require(phase == Phase::event, "double wakeup");
    detach();
    frame.rax = value;
    phase = Phase::scheduled;
}
} // namespace kernel

namespace {
Status enter(Thread &thread, EventWait intent) {
    TaskGuard state;
    auto batch = PendingBatch::freeze(thread, intent);
    return batch ? batch->enter(state) : batch.error();
}

Status enter(Thread &thread, bool wait, u64 timeout) {
    return enter(thread, {wait ? EnterMode::wait : EnterMode::flush, timeout});
}

PendingBatch prepare(Thread &thread, EventWait intent = {EnterMode::flush, 0}) {
    auto batch = PendingBatch::freeze(thread, intent);
    require(bool(batch), "unexpected malformed submission prefix");
    return *batch;
}

Status respond(Process &server, ReplyToken token, Status status, const Message &message) {
    TaskGuard state;
    return kernel::respond(server, token, status, message, state);
}

void pump(Process &process) {
    TaskGuard state(Owner{process});
    kernel::pump(process, state);
}

void abandon(Thread &thread) {
    RetiredRegions retired;
    TaskGuard state;
    kernel::abandon(thread, retired, state);
}

void disconnect(Process &process) {
    RetiredRegions retired;
    TaskGuard state;
    kernel::disconnect(process, retired, state);
}

Handle issued(Result<Handle> result, std::source_location where = std::source_location::current()) {
    require(result.has_value(), "missing handle", where);
    return *result;
}

struct Channel {
    FixtureProcess client{}, server{};
    Handle port{}, memory{};
    static constexpr u32 badge = 0xfedcbau;

    explicit Channel(HandleLimits limits = {}) {
        require(server.handles.prepare(limits) == Status::ok, "server handle policy");
        client.life = server.life = Life::running;
        client.id = 13;
        server.id = 23;
        auto listener = make_port(server, PortMode::bound);
        auto region = client.memory(1);
        require(listener && region, "create channel");
        memory = *region;
        require(client.inherit(server, {*listener, Rights::send, badge}, port) == Status::ok,
                "grant send right");
    }

    ~Channel() {
        require(!collect_stats().in_flight, "pending call survived sender exit");
        disconnect(server);
        {
            RetiredRegions retired;
            LeaseReleases leases;
            for (auto *process : {&client, &server}) {
                TaskGuard state(Owner{*process});
                process->life = Life::stopping;
                process->retire_handles(retired, leases);
                process->endpoint.reset();
                require(process->devices.idle() && !process->endpoint.pending() &&
                            !process->endpoint.notifications && !process->endpoint.listener,
                        "state survived endpoint reset");
            }
        }
        require(!count_handles() && !Region::count() && !allocated, "leaked channel resources");
    }
};

constexpr Message oversized{0, max_text + 1, {}, {}};

Message payload(u32 id) {
    Message message{.op = id, .length = max_text, .args = {~u64{id}}, .text = {}};
    message.text[0] = 'A';
    message.text[max_text - 1] = 'Z';
    return message;
}

u64 cookie(u32 id) {
    return (u64{id} << 32) | 0x10001;
}

void reuse_submissions() {
    Submissions sq{};
    Completions cq{};
    cq.thread.id = 9;
    EventLoop loop{Rings{&sq, &cq}};
    // Reuse every slot across both transitions, including all unused fields.
    for (unsigned turn = 0; turn < 3; ++turn) {
        for (u32 i = 0; i < depth; ++i) {
            const auto message = payload(i + turn);
            if (turn == 1) {
                require(loop.post_reply({cq.thread.id, cookie(i)}, Status::missing, message) ==
                            Status::ok,
                        "reuse request as reply");
                const Submission expected{0,
                                          {},
                                          {},
                                          {},
                                          Consent::none,
                                          message,
                                          SubmissionKind::reply,
                                          Status::missing,
                                          {cq.thread.id, cookie(i)}};
                require(!memcmp(&sq.entries[i], &expected, sizeof(expected)),
                        "stale request fields");
            } else {
                require(loop.post(Handle{3}, cookie(i), message, {7}, Rights::read).has_value(),
                        "reuse reply as request");
                const Submission expected{cookie(i),    {3},           {7},
                                          Rights::read, Consent::none, message};
                require(!memcmp(&sq.entries[i], &expected, sizeof(expected)), "stale reply fields");
            }
        }
        cq.submitted = sq.tail;
    }
}

struct ThreadRings {
    Thread &thread;
    Submissions sq{};
    Completions cq{};
    EventLoop loop{Rings{&sq, &cq}};

    ThreadRings(Process &owner, unsigned slot, u32 start = 0) : thread(threads[slot]) {
        // Match launch, including services with no initial grants.
        if (!owner.handles.segments())
            require(owner.handles.prepare() == Status::ok, "process handle storage");
        require(thread.phase == Phase::unused, "thread slot already live");
        const auto id = TaskId{thread.id}.next(slot);
        require(id && thread.queue.install(&sq, &cq), "thread queue setup");
        require(!owner.members.contains(thread), "duplicate thread membership");
        owner.members.push(thread);
        thread.process = &owner;
        cq.thread.id = thread.id = id;
        thread.phase = Phase::scheduled;
        sq.tail = sq.consumed = cq.tail = cq.submitted = thread.queue.consumed = start;
        cells[slot].object = &thread;
        cells[slot].owner.set(owner.gate);
    }

    ThreadRings(const ThreadRings &) = delete;

    ~ThreadRings() {
        thread.detach();
        abandon(thread);
        require(thread.process->members.contains(thread), "missing thread membership");
        thread.process->members.erase(thread);
        cells[&thread - threads].owner.set(nullptr);
        cells[&thread - threads].object = nullptr;
        require(!thread.queue.reserved, "retired queue still has requests");
        const auto id = thread.id;
        thread = {};
        thread.id = id;
    }

    void post(const Channel &c, u32 id, bool attach = false) {
        require(
            loop.post(c.port, cookie(id), payload(id), attach ? c.memory : Handle{}).has_value(),
            "post request");
    }

    // Inject malformed user data before the kernel reads the submission.
    Submission &last_submission() { return sq.entries[(sq.tail - 1) % depth]; }

    void flush() { require(enter(thread, false, 0) == Status::ok, "flush rings"); }

    void wait(u64 timeout = forever) {
        require(enter(thread, true, timeout) == Status::ok && thread.phase == Phase::event &&
                    waits[&thread - threads] == timeout,
                "wait did not block");
    }

    Event pop(Kind kind) {
        Event event{};
        require(thread.phase == Phase::scheduled && loop.try_pop(event) && event.kind == kind,
                "missing or unexpected completion");
        return event;
    }

    void empty() {
        Event event{};
        require(!loop.try_pop(event), "unexpected completion");
    }

    Event receive(const Channel &c, u32 id) {
        const auto event = pop(Kind::request);
        const auto expected = payload(id);
        require(event.token() && !event.cookie && event.status == Status::ok &&
                    event.source == c.client.id && event.badge == c.badge &&
                    !memcmp(&event.message, &expected, sizeof(expected)),
                "invalid request envelope or payload");
        return event;
    }

    void rejected(ReplyToken token, Status status) {
        const auto event = pop(Kind::rejected_reply);
        require(event.token() == token && event.status == status && !event.memory && !event.cookie,
                "reply rejection mismatch");
    }

    void response(u32 id, Status status, const Message &expected = {},
                  std::source_location where = std::source_location::current()) {
        const auto event = pop(Kind::response);
        require(event.cookie == cookie(id) && event.ticket() && event.origin == thread.id &&
                    !event.memory && event.status == status &&
                    !memcmp(&event.message, &expected, sizeof(expected)),
                "response mismatch", where);
    }
};

void service_pressure() {
    Channel c;
    ThreadRings rx(c.server, 0), first(c.client, 1), last(c.client, 2), queued(c.client, 3);

    struct Simulated {
        ThreadRings &rx;
        u64 &time, &remaining;
        unsigned &direct;

        Status post_reply(ReplyToken token, Status status, const Message &message) {
            return rx.loop.post_reply(token, status, message);
        }

        Status flush() { return enter(rx.thread, false, 0); }

        Status immediate(ReplyToken token, Status status, const Message &message) {
            ++direct;
            return respond(*rx.thread.process, token, status, message);
        }

        Deadline deadline(u64 delay) const {
            return Deadline::at_ns(monotonic::after(time, monotonic::milliseconds(delay)));
        }

        bool expired(Deadline limit) const { return !limit.remaining_ns(time); }

        Status wait_until(Event &event, Deadline limit) {
            remaining = monotonic::ceil_ms(limit.remaining_ns(time));
            if (!rx.loop.try_pop(event))
                return Status::timeout;
            time += monotonic::ms;
            return Status::ok;
        }
    };

    u64 time = 42, remaining = 0;
    unsigned direct = 0;
    services::ServiceLoop loop{Simulated{rx, time, remaining, direct}};
    ReplyToken tokens[depth]{};
    for (unsigned i = 0; i < depth; ++i)
        first.post(c, i);
    first.flush();
    rx.flush();
    for (unsigned i = 0; i < depth; ++i)
        tokens[i] = rx.receive(c, i).token();
    last.post(c, 42);
    last.flush();
    rx.flush();
    const auto extra = rx.receive(c, 42);

    // Keep all completions occupied while 17 older calls become ready.
    for (unsigned i = 0; i < depth; ++i)
        queued.post(c, i + 100);
    queued.flush();
    rx.flush();
    for (unsigned i = 0; i < depth; ++i)
        loop.respond(tokens[i], Status::ok, payload(i));
    loop.respond(extra.token(), Status::missing, payload(42));
    require(direct == 1, "full CQ must use exactly one direct reply");
    last.response(42, Status::missing, payload(42));
    first.empty();

    for (unsigned i = 0; i < depth; ++i)
        tokens[i] = rx.receive(c, i + 100).token();
    for (auto token : tokens)
        loop.respond(token);
    require(direct == 1 && loop.flush() == Status::ok, "prefix flush did not recover");
    for (unsigned i = 0; i < depth; ++i) {
        first.response(i, Status::ok, payload(i));
        queued.response(i + 100, Status::ok);
    }
    first.empty();
    last.empty();
    queued.empty();
    rx.empty();
    require(!collect_stats().in_flight, "leaked service credits");

    // Rejected completions consume the same deadline.
    for (unsigned i = 0; i < 3; ++i)
        loop.respond(tokens[i]);
    require(loop.flush() == Status::ok, "late reply flush");
    Event event{};
    require(loop.wait(event, 5) == Status::timeout && remaining == 2,
            "a cancelled client restarted the full timeout");
    loop.respond(tokens[0]);
    rx.last_submission().port = c.port;
    require(loop.flush() == Status::ok && loop.wait(event) == Status::invalid,
            "server hid a malformed reply");
}

void direct_delivery() {
    Channel c;
    c.server.endpoint.mailbox.limit = 0;
    ThreadRings rx(c.server, 1), tx(c.client, 0);
    tx.post(c, 0, true);
    tx.flush();
    tx.response(0, Status::busy);
    const auto before = collect_stats();
    rx.wait(7);
    tx.post(c, 1, true);
    tx.wait();
    const auto request = rx.receive(c, 1);
    auto *grant = c.server.lookup(request.memory, Object::region);
    require(grant && grant->rights == Rights::read &&
                grant->region == c.client.lookup(c.memory)->region &&
                count_handles() == before.handles + 1,
            "incorrect memory grant");
    require(c.client.close(c.memory) == Status::ok && Region::count() == 1,
            "sender closed receiver's reference");
    require(respond(c.client, request.token(), Status::ok, {}) == Status::denied,
            "wrong process replied");
    require(respond(c.server, request.token(), Status::ok, oversized) == Status::invalid,
            "oversized reply accepted");
    require(collect_stats().in_flight == 1 && tx.thread.phase == Phase::event,
            "rejection consumed token");
    require(respond(c.server, request.token(), Status::missing, payload(2)) == Status::ok,
            "valid reply");
    require(respond(c.server, request.token(), Status::ok, {}) == Status::denied,
            "duplicate reply accepted");
    tx.response(1, Status::missing, payload(2));
    tx.empty();
    require(c.server.close(request.memory) == Status::ok && !Region::count(), "release last grant");
    require(collect_stats().submissions == before.submissions + 1 &&
                collect_stats().replies == before.replies + 1 && !collect_stats().in_flight,
            "direct delivery counters");
}

void last_grants() {
    for (bool sender_exit : {false, true}) {
        Channel c;
        auto observation = watch_frames({Owner{c.client}, Owner{c.server}});
        ThreadRings tx(c.client, 0);
        for (u32 i = 0; i < depth; ++i) {
            if (i) {
                auto region = c.client.memory(1);
                require(bool(region), "create independent region");
                c.memory = *region;
            }
            auto *cap = c.client.lookup(c.memory);
            require(cap && cap->region->frame(0, true), "make grant resident");
            tx.post(c, i, true);
            tx.flush();
            require(c.client.close(c.memory) == Status::ok, "transfer last reference");
        }
        require(allocated == depth + 1 && Region::count() == depth, "resident mailbox grants");
        {
            RetiredRegions retired;
            TaskGuard state;
            if (sender_exit)
                kernel::abandon(tx.thread, retired, state);
            else
                kernel::disconnect(c.server, retired, state);
            require(retired && allocated == depth + 1 && !Region::count() &&
                        !collect_stats().in_flight && count_handles() == 2,
                    "retirement must detach before release");
        }
        require(!allocated, "retired pages or slab survived unlock");
        if (!sender_exit)
            for (u32 i = 0; i < depth; ++i)
                tx.response(i, Status::peer_closed);
    }
}

void cancellation() {
    Channel c;
    ThreadRings rx(c.server, 0);
    const auto baseline = count_handles();
    Event delivered{};
    {
        ThreadRings tx(c.client, fixture_threads - 1);
        tx.post(c, 1, true);
        tx.flush();
        rx.flush();
        delivered = rx.receive(c, 1);
        tx.post(c, 2, true);
        tx.flush();
        require(collect_stats().in_flight == 2 && count_handles() == baseline + 2,
                "pending grants");
    }
    require(!collect_stats().in_flight && count_handles() == baseline + 1 &&
                c.server.close(delivered.memory) == Status::ok,
            "exit must revoke only undelivered grants");

    ThreadRings next(c.client, fixture_threads - 1);
    next.post(c, 3);
    next.flush();
    rx.flush();
    auto fresh = rx.receive(c, 3);
    rx.empty();
    require(delivered.token() != fresh.token() &&
                respond(c.server, delivered.token(), Status::ok, {}) == Status::denied,
            "stale reply reached reused thread slot");
    require(respond(c.server, fresh.token(), Status::ok, {}) == Status::ok, "fresh token rejected");
    next.response(3, Status::ok);
    next.empty();
}

void mapping_pin() {
    FixtureProcess owner{};
    owner.life = Life::running;
    auto original = owner.memory(1);
    require(original.has_value(), "original mapping handle");
    const MapRequest request{.memory = *original};
    std::jthread mapper([&] {
        host_cpu = 1;
        require(owner.map(request) == page_size, "mapping changed after handle reuse");
    });
    mapping_pinned.wait();
    Guard table;
    require(table.try_acquire(owner.handles.lock(*original)), "mapping retained the handle lock");
    table.reset();
    require(owner.try_close_memory(*original) == Status::ok, "close mapped handle");
    auto replacement = owner.memory(2);
    require(replacement && *replacement != *original && Region::count() == 2 &&
                owner.map(request) == std::unexpected(Status::denied),
            "stale mapping handle or premature object release");
    resume_mapping.count_down();
    mapper.join();
    require(Region::count() == 1 && owner.try_close_memory(*replacement) == Status::ok &&
                !Region::count(),
            "region retained after mapping finished");
}

void handle_limits() {
    FixtureProcess p{};
    auto observation = watch_frames(Owner{p});
    p.life = Life::running;
    constexpr unsigned quota = 2 * HandleTable::per_segment + 7;
    require(p.handles.prepare({quota}) == Status::ok, "partial handle segment");
    p.handles[0].generation = Capability::last_generation - 1;
    auto last = p.memory(1);
    require(last && HandleTable::generation(*last) == Capability::last_generation &&
                p.try_close_memory(*last) == Status::ok &&
                p.try_close_memory(*last) == Status::denied,
            "exhausted generation recycled");
    Handle live[quota - 1]{};
    for (auto &handle : live) {
        auto object = p.memory(1);
        require(object.has_value(), "early slot exhaustion");
        handle = *object;
    }
    require(p.memory(1) == std::unexpected(Status::limit) && Region::count() == quota - 1 &&
                count_handles() == quota - 1,
            "failed publication leaked an object");
    {
        TaskGuard control(Owner{p});
        require(p.try_close_memory(live[0]) == Status::busy, "entered closed admission");
        p.life = Life::stopping;
    }
    require(p.memory(1) == std::unexpected(Status::cancelled) &&
                p.try_close_memory(live[0]) == Status::cancelled,
            "local edit of stopped process");
    p.life = Life::running;
    for (auto handle : live)
        require(p.try_close_memory(handle) == Status::ok, "lost handle after rejection");
    require(!count_handles() && !Region::count() && !allocated, "leaked exhausted table");
}

// The frame allowance belongs to the allocator stub, never to production.
struct MetadataBudget {
    explicit MetadataBudget(unsigned n) { remaining_pages = n; }

    ~MetadataBudget() { remaining_pages = ~0u; }

    MetadataBudget(const MetadataBudget &) = delete;
    MetadataBudget &operator=(const MetadataBudget &) = delete;
};

void service_leases() {
    Channel c;
    auto &port = *c.server.endpoint.listener;
    ThreadRings tx(c.client, 0), rx(c.server, 1);
    constexpr u64 key = ~u64{};
    const auto first = issued(c.client.create_lease(c.port));
    const auto second = issued(c.client.create_lease(c.port));
    const auto unrelated =
        issued(c.client.create_lease(issued(make_port(c.client, PortMode::detached))));
    require(c.client.create_lease(c.memory) == std::unexpected(Status::denied),
            "created a lease on a non-port");
    tx.post(c, 1);
    tx.flush();
    rx.flush();
    const auto token = rx.receive(c, 1).token();
    const auto check = [&](Handle handle, u64 value = 0) {
        TaskGuard state;
        return lease_key(c.server, token, handle, value, state);
    };
    constexpr auto denied = std::unexpected(Status::denied);
    require(check(first) == denied && check(c.memory, key) == denied &&
                check(unrelated, key) == denied && check(c.port, key) == denied,
            "wrong lease authority");
    {
        MetadataBudget fail(0);
        require(check(first, key) == std::unexpected(Status::no_memory) &&
                    !port.leases.watch(key, c.server.id),
                "allocation failure published a lease");
    }
    require(check(first, key) == key && check(second, key) == key && check(first) == key &&
                check(first, key) == denied && check(first, 1) == denied,
            "immutable full-width lease key");
    require(respond(c.server, token, Status::ok, {}) == Status::ok && check(first) == denied,
            "retired request resolved a handle");
    tx.response(1, Status::ok);

    FixtureProcess child{};
    require(child.inherit_handles(c.client) == Status::ok && port.leases.watch(key, c.server.id),
            "inherited lease");
    require(c.client.close(first) == Status::ok && c.client.close(second) == Status::ok &&
                port.leases.watch(key, c.server.id),
            "parent closed an inherited lease");
    rx.wait();
    {
        RetiredRegions retired;
        LeaseReleases leases;
        TaskGuard state(Owner{child});
        child.retire_handles(retired, leases);
        require(leases && !port.leases.watch(key, c.server.id) && rx.thread.phase == Phase::event,
                "last drop not detached from delivery");
    }
    (void)rx.pop(Kind::lease_expired);
    rx.empty();

    // Distinct keys released before a receive produce one recheck hint.
    tx.post(c, 2);
    tx.flush();
    rx.flush();
    const auto fresh = rx.receive(c, 2).token();
    for (unsigned i = 0; i < 2; ++i) {
        const auto handle = issued(c.client.create_lease(c.port));
        TaskGuard state;
        require(lease_key(c.server, fresh, first, 0, state) == denied &&
                    lease_key(c.server, fresh, handle, key - i, state) == key - i &&
                    port.leases.watch(key - i, c.server.id),
                "slot reuse or key collision");
        state.reset();
        require(c.client.close(handle) == Status::ok, "last close");
    }
    rx.flush();
    (void)rx.pop(Kind::lease_expired);
    rx.empty();
    require(respond(c.server, fresh, Status::ok, {}) == Status::ok, "fresh token rejected");
    tx.response(2, Status::ok);

    const auto ticket = tx.loop.post(c.port, cookie(3), payload(3));
    require(ticket.has_value(), "post live lease request");
    tx.flush();
    rx.flush();
    const auto live = rx.receive(c, 3).token();
    // The last drop races with the listener's decision to retain storage.
    // A positive watch must always have a matching expiry, including when
    // the hint is posted before the listener enters its receive loop.
    constexpr unsigned races = 128;
    Handle racing;
    std::barrier phase(2);
    std::jthread closer([&] {
        host_cpu = 1;
        for (unsigned i = 0; i < races; ++i) {
            phase.arrive_and_wait();
            require(c.client.close(racing) == Status::ok, "concurrent last close");
            phase.arrive_and_wait();
        }
    });
    for (unsigned i = 0; i < races; ++i) {
        racing = issued(c.client.create_lease(c.port));
        TaskGuard state;
        require(lease_key(c.server, live, racing, key, state) == key, "new group failed");
        state.reset();
        phase.arrive_and_wait();
        const bool armed = port.leases.watch(key, c.server.id);
        phase.arrive_and_wait();
        rx.flush();
        if (armed)
            (void)rx.pop(Kind::lease_expired);
        rx.empty();
        require(!port.leases.watch(key, c.server.id), "released key remained indexed");
    }
    const auto final = issued(c.client.create_lease(c.port));
    TaskGuard state;
    require(cancel_request(tx.thread, *ticket) == Status::ok &&
                lease_key(c.server, live, final, key, state) == denied,
            "cancelled token rebound a lease");
    state.reset();
    tx.response(3, Status::cancelled);
}

void table_growth() {
    const auto before = metadata_pages.load();
    FixtureProcess owner{};
    owner.life = Life::running;
    {
        MetadataBudget none(0);
        require(owner.handles.prepare() == Status::no_memory && !owner.handles.segments(),
                "partial root after page failure");
    }
    require(owner.handles.prepare() == Status::ok, "retry root");
    {
        MetadataBudget none(0);
        require(make_port(owner, PortMode::anonymous) == std::unexpected(Status::no_memory) &&
                    !owner.endpoint.listener && !count_handles(),
                "published a listener without storage");
    }

    auto object = Region::create(page_size);
    require(bool(object), "shared test object");
    RetiredRegions retired;
    LeaseReleases leases;
    TaskGuard state(Owner{owner});
    const auto grant = [&] { return owner.grant(*object, Rights::read); };
    const auto first = issued(grant());
    const auto *stable = owner.lookup(first);
    require(stable && first.value > ~u32{} && !owner.lookup(Handle{u32(first.value)}) &&
                !owner.lookup(Handle{first.value | (1ull << 63)}) &&
                !owner.lookup(Handle{first.value & (~u64{} << 32)}) &&
                !owner.lookup(Handle{~u64{}}),
            "malformed index or generation accepted");
    constexpr auto segment = HandleTable::per_segment;
    const auto fill_to = [&](u32 n) {
        while (count_handles() < n)
            (void)issued(grant());
        require(owner.lookup(first) == stable && object->refs == u64(n) + 1,
                "growth moved a capability or lost references");
    };
    const auto rollback = [&](unsigned pages) {
        const auto storage = metadata_pages.load();
        const auto handles = count_handles();
        const auto depth = owner.handles.segments();
        for (unsigned n = 0; n < pages; ++n) {
            MetadataBudget fail(n);
            require(grant() == std::unexpected(Status::no_memory) &&
                        storage == metadata_pages.load() && count_handles() == handles &&
                        object->refs == handles + 1 && owner.handles.segments() == depth &&
                        owner.lookup(first) == stable,
                    "incomplete directory path escaped");
        }
    };
    fill_to(segment);
    rollback(2);
    fill_to(2 * segment + 1);
    {
        FixtureProcess copy{};
        const auto storage = metadata_pages.load();
        const auto refs = object->refs;
        for (unsigned n = 0; n < 4; ++n) {
            MetadataBudget fail(n);
            require(copy.inherit_handles(owner) == Status::no_memory && !copy.handles.segments() &&
                        object->refs == refs && metadata_pages.load() == storage,
                    "failed fork retained slots or references");
        }
        require(copy.inherit_handles(owner) == Status::ok && copy.lookup(first) &&
                    copy.lookup(first) != stable && copy.lookup(first)->region == object.get(),
                "multi-segment fork snapshot");
        copy.retire_handles(retired, leases);
        require(object->refs == refs && !retired, "fork release");
    }

    // The next segment needs a second directory level. Every failed
    // allocation must leave the current level and its entries reachable.
    constexpr unsigned boundary = segment * (page_size / sizeof(u64));
    fill_to(boundary);
    rollback(3);
    auto high = issued(grant());
    Handle replacement{};
    require(HandleTable::index(high) >= boundary && owner.lookup(high)->region == object.get(),
            "second radix tier");
    {
        MetadataBudget none(0);
        require(owner.close(high, retired, state) == Status::ok && !owner.lookup(high),
                "high generation stayed reachable");
        owner.handles.next = HandleTable::stripe(HandleTable::index(high));
        replacement = issued(grant());
        require(HandleTable::index(replacement) == HandleTable::index(high) &&
                    high != replacement && !owner.lookup(high),
                "high slot reuse");
    }
    // Leave a live segment on each side of the gap. The next snapshot
    // inherits the gap and also retires the peak segment.
    owner.handles.allocated([&](u32 i, Capability &cap) {
        if (i >= segment && i < boundary)
            cap.clear(owner, i, retired, leases);
    });
    {
        FixtureProcess child{}, copy{};
        const auto storage = metadata_pages.load();
        {
            MetadataBudget fail(2);
            require(child.inherit_handles(owner) == Status::no_memory &&
                        metadata_pages.load() == storage && object->refs == segment + 2,
                    "partial sparse copy escaped");
        }
        {
            MetadataBudget compact(owner.handles.segments() - 1);
            require(child.inherit_handles(owner) == Status::ok && child.lookup(first) &&
                        child.lookup(replacement) && !child.lookup(HandleTable::encode(segment, 1)),
                    "lost a live segment around a sparse gap");
        }
        child.lookup(replacement)->clear(child, HandleTable::index(replacement), retired, leases);
        require(copy.inherit_handles(child) == Status::ok && !copy.lookup(replacement),
                "cold snapshot revived an old generation");
        child.retire_handles(retired, leases);
        const auto footprint = metadata_pages.load();
        for (unsigned n = 0; n < 2; ++n) {
            MetadataBudget fail(n);
            require(copy.grant(*object, Rights::read) == std::unexpected(Status::no_memory) &&
                        !copy.lookup(replacement) && metadata_pages.load() == footprint,
                    "failed sparse restore lost its history");
        }

        // A reader with just the bank lock may race page publication.
        std::latch sampled(1);
        std::jthread observer([&](std::stop_token stop) {
            host_cpu = 1;
            sampled.count_down();
            while (!stop.stop_requested()) {
                Guard guard(copy.handles.lock(high));
                require(!copy.lookup(high) && !copy.lookup(replacement),
                        "sparse restore exposed an old name");
            }
        });
        sampled.wait();
        for (unsigned n = segment; n < boundary + segment; ++n) {
            const auto h = issued(copy.grant(*object, Rights::read));
            const auto i = HandleTable::index(h);
            const auto expected = i == HandleTable::index(high) ? 3u : i < boundary ? 2u : 1u;
            require(i >= segment && i < boundary + segment &&
                        HandleTable::generation(h) == expected,
                    "sparse restore lost per-slot generations");
        }
        observer.request_stop();
        observer.join();
        copy.retire_handles(retired, leases);
        require(object->refs == segment + 2, "sparse copy leaked references");
    }
    owner.life = Life::stopping;
    owner.retire_handles(retired, leases);
    require(!retired && !count_handles() && object->refs == 1, "tiered table references");
    owner.handles.reset();
    require(metadata_pages.load() == before, "tiered table metadata release");
}

void competing_growth() {
    constexpr unsigned workers = 4, per_worker = 83;
    FixtureProcess p{};
    p.life = Life::running;
    const auto root = issued(p.memory(1));
    const auto *stable = p.lookup(root);
    std::barrier phase(workers + 1);
    std::jthread cpu[workers];
    Handle slots[workers][per_worker]{};
    for (unsigned i = 0; i < workers; ++i) {
        cpu[i] = std::jthread([&, i] {
            host_cpu = i + 1;
            for (unsigned pass = 0; pass < 2; ++pass) {
                for (auto &handle : slots[i]) {
                    handle = issued(p.memory(i + 1));
                    Guard guard(p.handles.lock(root));
                    require(p.lookup(root) == stable, "reader observed a moved slot");
                }
                phase.arrive_and_wait();
                phase.arrive_and_wait();
                const auto peer = (i + 1) % workers;
                for (auto handle : slots[peer]) {
                    {
                        Guard guard(p.handles.lock(handle));
                        auto *cap = p.lookup(handle, Object::region);
                        require(cap && cap->region->length == (peer + 1) * page_size,
                                "partially initialized cross-CPU slot");
                    }
                    auto status = p.try_close_memory(handle);
                    if (status == Status::busy)
                        status = p.close(handle);
                    require(status == Status::ok, "cross-CPU slot close");
                }
                phase.arrive_and_wait();
                phase.arrive_and_wait();
            }
        });
    }
    unsigned pages = 0;
    for (unsigned pass = 0; pass < 2; ++pass) {
        phase.arrive_and_wait();
        require(count_handles() == workers * per_worker + 1 && p.handles.segments() >= 3,
                "lost concurrent growth");
        if (!pass)
            pages = metadata_pages.load();
        else
            require(metadata_pages.load() == pages, "second pass grew past the high-water mark");
        phase.arrive_and_wait();
        phase.arrive_and_wait();
        for (auto &row : slots)
            for (auto stale : row)
                require(!p.lookup(stale), "concurrent close left a live handle");
        phase.arrive_and_wait();
    }
    for (auto &thread : cpu)
        thread.join();
    require(p.try_close_memory(root) == Status::ok && !count_handles() && !Region::count() &&
                !allocated,
            "competing growth leaked a capability");
}

void concurrent_handles() {
    constexpr unsigned lanes = 4, rounds = 512;
    FixtureProcess p{};
    p.life = Life::running;
    Handle live[lanes]{};
    std::barrier phase(lanes + 1);
    std::jthread workers[lanes];
    for (unsigned i = 0; i < lanes; ++i) {
        workers[i] = std::jthread([&, i] {
            host_cpu = i + 1;
            Handle stale{};
            for (unsigned n = 0; n < rounds; ++n) {
                auto item = p.memory(i + 1);
                require(item.has_value(), "concurrent publication");
                live[i] = *item;
                phase.arrive_and_wait();
                const auto peer = (i + 1) % lanes;
                auto current = live[peer];
                {
                    Guard table(p.handles.lock(current));
                    auto *cap = p.lookup(current, Object::region);
                    require(cap && cap->region->length == (peer + 1) * page_size &&
                                cap->rights == Rights::memory_all,
                            "partial capability");
                }
                if (stale) {
                    Guard table(p.handles.lock(stale));
                    require(!p.lookup(stale), "stale capability");
                }
                auto rc = p.try_close_memory(current);
                if (rc == Status::busy)
                    rc = p.close(current);
                require(rc == Status::ok, "remote close");
                stale = current;
                phase.arrive_and_wait();
            }
        });
    }
    const auto inspect = [&] {
        TaskGuard control(Owner{p});
        FixtureProcess child{};
        require(child.inherit_handles(p) == Status::ok, "concurrent handle snapshot");
        unsigned count = 0;
        RetiredRegions retired;
        LeaseReleases leases;
        child.handles.allocated([&](unsigned slot, Capability &cap) {
            require(cap.kind == Object::region && cap.region == p.handles[slot].region &&
                        cap.generation == p.handles[slot].generation,
                    "fork observed incomplete slot");
            ++count;
            cap.clear(child, slot, retired, leases);
        });
        require(count_handles() == count && !retired, "inconsistent handle accounting");
    };
    for (unsigned n = 0; n < rounds; ++n) {
        inspect();
        phase.arrive_and_wait();
        inspect();
        phase.arrive_and_wait();
    }
    for (auto &worker : workers)
        worker.join();
    require(!count_handles() && !Region::count() && !allocated, "leaked cross-CPU objects");
}

void publication() {
    FixtureProcess first{}, second{};
    first.life = second.life = Life::running;
    auto handle = make_port(first, PortMode::detached);
    require(handle.has_value(), "create detached listener");
    auto &listener = *first.lookup(*handle)->port;
    require(listener.bind(second) && !listener.destination() && !listener.bind(first) &&
                first.close(*handle) == Status::busy,
            "launch reservation");
    listener.unbind(second);
    require(listener.bind(first) && !listener.destination(), "rollback draft reservation");
    listener.publish(true);
    require(listener.destination() == first.gate, "missing publication");
    listener.publish(false);
    require(!listener.destination() && listener.binding() == first.gate && !listener.bind(second),
            "unpublished server lost its reservation");
    listener.unbind(first);
    require(first.close(*handle) == Status::ok, "close released port");

    constexpr auto last = fixture_threads - 1;
    for (auto *p : {&first, &second}) {
        require(!cells[last].owner.get(), "retired identity retained");
        ThreadRings rings(*p, last);
        require(cells[last].owner.get() == p->gate, "owner slot publication");
    }
    require(!cells[last].owner.get(), "owner survived reuse");
}

void private_endpoints() {
    FixtureProcess owner{}, spare{};
    owner.life = spare.life = Life::running;
    ThreadRings client(spare, 0);
    // Pin enough unbound listeners to cross the old port and handle
    // ceilings while reusing just one receiving process.
    std::array<Handle, 257> pinned{};
    Port *first = nullptr;
    for (auto &send : pinned) {
        auto listener = make_port(owner, PortMode::anonymous);
        auto *port = owner.endpoint.listener;
        require(listener && port && port->anonymous && port != first, "anonymous listener");
        if (!first)
            first = port;
        Handle copy{};
        require(spare.inherit(owner, {*listener, Rights::send, 42}, copy) == Status::denied,
                "private endpoint delegated a badge");
        require(make_port(owner, PortMode::anonymous) == std::unexpected(Status::conflict),
                "two private listeners");
        send = issued(spare.grant(*port, 0, Rights::send));
        require(client.loop.post(send, cookie(7), {}).has_value(), "submit to private port");
        client.wait();
        require(owner.close(*listener) == Status::ok && !owner.endpoint.listener,
                "release bound anonymous listener");
        client.response(7, Status::peer_closed);
    }
    auto reserved = make_port(spare, PortMode::detached);
    require(reserved && spare.close(*reserved) == Status::ok, "independent managed port");
    require(spare.lookup(pinned.front())->port == first && !first->destination(),
            "disconnected listener lost its stable address");
    for (auto handle : pinned)
        require(spare.close(handle) == Status::ok, "release detached peer");
    require(!count_handles() && !collect_stats().in_flight, "private endpoint cleanup");
}

void worker_exit() {
    Channel channel;
    ThreadRings tx(channel.client, 1);
    const auto baseline = count_handles();
    ReplyToken live;
    Handle grant;
    {
        ThreadRings worker(channel.server, 2, ~u32{} - 2);
        for (u32 i = 0; i < depth; ++i)
            tx.post(channel, i, true);
        tx.wait();
        worker.flush();
        const auto read = worker.receive(channel, 0);
        live = read.token();
        grant = read.memory;
        require(count_handles() == baseline + depth, "published worker grants");
    }
    require(collect_stats().in_flight == 1 && count_handles() == baseline + 1,
            "unread worker requests");
    for (u32 i = 1; i < depth; ++i)
        tx.response(i, Status::cancelled);
    require(respond(channel.server, live, Status::ok, {}) == Status::ok &&
                channel.server.close(grant) == Status::ok,
            "consumed worker token and grant outlive thread");
    tx.response(0, Status::ok);

    // The client goes away and reuses its origin before the worker exits.
    // Cancellation must still release the unread grant and leave the new
    // token alone.
    {
        ThreadRings worker(channel.server, 2);
        tx.post(channel, 42, true);
        tx.flush();
        worker.flush();
        abandon(tx.thread);
        tx.post(channel, 43);
        tx.flush();
        worker.sq.consumed += depth + 1;
    }
    require(count_handles() == baseline && collect_stats().in_flight == 1,
            "worker exit hit reused origin");
    ThreadRings survivor(channel.server, 3);
    survivor.flush();
    require(respond(channel.server, survivor.receive(channel, 43).token(), Status::ok, {}) ==
                Status::ok,
            "delivery after cancellation");
    tx.response(43, Status::ok);
}

void receiver_exit() {
    Channel c;
    ThreadRings rx(c.server, 1), tx(c.client, 2), other(c.client, 3);
    const auto before = collect_stats();
    tx.post(c, 1, true);
    tx.wait();
    rx.flush();
    auto delivered = rx.receive(c, 1);
    // A client with all credits reserved must still receive every failure.
    for (u32 i = 0; i < depth; ++i)
        other.post(c, i + 2, true);
    other.wait();
    require(collect_stats().in_flight == depth + 1 && count_handles() == before.handles + depth + 1,
            "queued grants before disconnect");
    disconnect(c.server);
    require(!collect_stats().in_flight && count_handles() == before.handles + 1 &&
                c.server.close(delivered.memory) == Status::ok,
            "disconnect grant accounting");
    require(respond(c.server, delivered.token(), Status::ok, {}) == Status::denied,
            "closed receiver retained reply token");
    tx.response(1, Status::peer_closed);
    for (u32 i = 0; i < depth; ++i)
        other.response(i + 2, Status::peer_closed);
    tx.post(c, 99, true);
    tx.flush();
    tx.response(99, Status::peer_closed);
    rx.flush();
    rx.empty();
    require(collect_stats().replies == before.replies &&
                collect_stats().submissions == before.submissions + depth + 2 &&
                count_handles() == before.handles,
            "disconnect counters");
}

void timeout() {
    Channel c;
    ThreadRings rx(c.server, 0), tx(c.client, 1);
    require(enter(rx.thread, true, 0) == Status::timeout, "zero wait");
    rx.wait(2);
    rx.thread.unblock(result(Status::timeout));
    tx.post(c, 1);
    tx.wait(3);
    rx.empty();
    tx.thread.unblock(result(Status::timeout));
    require(collect_stats().in_flight == 1 && enter(tx.thread, true, 0) == Status::timeout,
            "wait timeout cancelled a call");
    rx.flush();
    require(respond(c.server, rx.receive(c, 1).token(), Status::ok, {}) == Status::ok,
            "late reply");
    tx.response(1, Status::ok);
    tx.wait();
    c.client.endpoint.notifications = 0x21;
    pump(c.client);
    require(tx.pop(Kind::notification).message.args[0] == 0x21, "notification wakeup");
    tx.empty();
}

void saturated_inbox() {
    constexpr usize inbox_size = 3 * depth;
    Channel c;
    c.server.endpoint.mailbox.limit = inbox_size;
    std::array<std::optional<ThreadRings>, inbox_size / depth> senders;
    ThreadRings other(c.client, 0), rx(c.server, 1);
    const auto handles = count_handles();
    for (unsigned n = 0; n < senders.size(); ++n) {
        auto &source = senders[n].emplace(c.client, n + 2);
        for (unsigned i = 0; i < depth; ++i)
            source.post(c, n * depth + i);
        source.flush();
    }
    require(c.server.endpoint.mailbox.waiting == inbox_size &&
                collect_stats().in_flight == inbox_size,
            "fill all inbox credits");
    other.post(c, 99, true);
    other.flush();
    other.response(99, Status::busy);
    require(count_handles() == handles, "full mailbox retained a grant");

    // Cancel a full batch in the middle of the list, then re-use those
    // credits from another thread. Requests already accepted keep FIFO order.
    const auto hole = senders.size() / 2;
    senders[hole].reset();
    for (unsigned i = 0; i < depth; ++i)
        other.post(c, inbox_size + i);
    other.flush();
    for (unsigned n = 0; n <= senders.size(); ++n) {
        if (n == hole)
            continue;
        auto &sender = n == senders.size() ? other : *senders[n];
        rx.flush();
        for (unsigned i = 0; i < depth; ++i) {
            const unsigned id = n * depth + i;
            auto call = rx.receive(c, id);
            require(respond(c.server, call.token(), Status::ok, {}) == Status::ok,
                    "reply after queue splice");
            sender.response(id, Status::ok);
        }
    }
    require(!collect_stats().in_flight && !c.server.endpoint.mailbox.waiting,
            "unreleased mailbox slot");
}

// A detached server can owe responses to more distinct owners than
// fit in a submission's gate set. Each pending grant is its last pin.
void disconnect_fan_in() {
    constexpr unsigned count = depth + 1;
    FixtureProcess server{}, sources[count]{};
    server.life = Life::running;
    server.endpoint.mailbox.limit = count;
    const auto listener = issued(make_port(server, PortMode::bound));
    std::optional<ThreadRings> clients[count];
    for (unsigned i = 0; i < count; ++i) {
        auto &source = sources[i];
        source.life = Life::running;
        source.id = TaskId{}.next(i);
        auto &tx = clients[i].emplace(source, i);
        const auto send = issued(source.grant(*server.endpoint.listener, 0, Rights::send));
        const auto region = issued(source.memory(1));
        require(tx.loop.post(send, cookie(i), {}, region).has_value(), "fan-in grant");
        tx.flush();
        require(source.close(send) == Status::ok && source.close(region) == Status::ok,
                "drop fan-in source references");
    }
    require(server.endpoint.mailbox.waiting == count && Region::count() == count,
            "missing fan-in grants");
    disconnect(server);
    for (unsigned i = 0; i < count; ++i)
        clients[i]->response(i, Status::peer_closed);
    require(!collect_stats().in_flight && !server.endpoint.mailbox.active.first &&
                !server.endpoint.mailbox.waiting && !Region::count() && !allocated &&
                server.close(listener) == Status::ok && !count_handles(),
            "multi-owner disconnect retained grants or credits");
}

void backpressure() {
    Channel c;
    // Both counters cross UINT32_MAX during this batch.
    ThreadRings tx(c.client, 0, ~u32{} - 1), rx(c.server, 2, ~u32{} - 2);
    const auto before = collect_stats();
    for (u32 i = 0; i < depth; ++i)
        tx.post(c, i);
    require(tx.loop.post(c.port, 1, {}) == std::unexpected(Status::busy), "full submission ring");
    tx.flush();
    require(collect_stats().in_flight == depth, "admitted batch");
    tx.post(c, depth);
    require(enter(tx.thread, false, 0) == Status::busy, "reserved credits overwritten");

    rx.flush();
    std::array<ReplyToken, depth> tokens{};
    for (u32 i = 0; i < depth; ++i)
        tokens[i] = rx.receive(c, i).token();
    for (u32 i = depth; i; --i)
        require(rx.loop.post_reply(tokens[i - 1]) == Status::ok, "enqueue out-of-order reply");
    require(rx.loop.post_reply({}) == Status::busy, "full reply batch");
    // One entry publishes every reply and waits for the next request.
    rx.wait(7);
    tx.flush();
    require(!collect_stats().in_flight, "unread completions overwritten");
    for (u32 i = depth; i; --i)
        tx.response(i - 1, Status::ok);

    // Retrying after consumption must process the deferred SQE exactly once.
    tx.wait();
    require(respond(c.server, rx.receive(c, depth).token(), Status::ok, {}) == Status::ok, "retry");
    tx.response(depth, Status::ok);
    tx.empty();
    require(collect_stats().submissions == before.submissions + depth + 1 &&
                collect_stats().replies == before.replies + depth + 1 && !collect_stats().in_flight,
            "batch counters");
}

void route(ThreadRings &endpoint, bool block = false, Thread *wake = nullptr);

// The receiver may itself be a client. Fill every possible number of
// credits with requests in the opposite direction, including ring wrap.
void partial_delivery(bool attach, bool split) {
    for (u32 held = 0; held <= depth; ++held) {
        Channel c;
        auto listener = make_port(c.client, PortMode::bound);
        Handle reverse;
        require(listener && c.server.inherit(c.client, {*listener, Rights::send, c.badge},
                                             reverse) == Status::ok,
                "reverse route");
        ScopeExit close{[&] { disconnect(c.client); }};
        ThreadRings tx(c.client, 1, ~u32{} - 8), rx(c.server, 0, ~u32{} - 4);
        std::array<ReplyToken, depth> echoes{}, calls{};
        for (u32 i = 0; i < held; ++i)
            require(rx.loop.post(reverse, cookie(i), payload(i)).has_value(), "reverse submit");
        rx.wait();
        tx.flush();
        for (u32 i = 0; i < held; ++i)
            echoes[i] = tx.pop(Kind::request).token();

        const u32 delivered = depth - held;
        // With a second waiter the remaining suffix can transfer directly.
        // An exhausted first receiver is not linked at all.
        std::optional<ThreadRings> spare;
        if (split && held)
            spare.emplace(c.server, 2, ~u32{} - 2).wait();
        for (u32 i = 0; i < depth; ++i)
            tx.post(c, i, attach);
        route(tx, true, spare ? &spare->thread : delivered ? &rx.thread : nullptr);
        const auto receive = [&](ThreadRings &receiver, u32 i) {
            auto event = receiver.receive(c, i);
            require(bool(event.memory) == attach &&
                        (!attach || c.server.try_close_memory(event.memory) == Status::ok),
                    "missing or duplicate attachment");
            return event.token();
        };
        for (u32 i = 0; i < delivered; ++i)
            calls[i] = receive(rx, i);
        rx.empty();
        if (spare) {
            require(!c.server.endpoint.mailbox.waiting, "queued behind an available receiver");
            for (u32 i = delivered; i < depth; ++i)
                calls[i] = receive(*spare, i);
            spare->empty();
        }
        for (u32 i = 0; i < held; ++i) {
            require(respond(c.client, echoes[i], Status::ok, {}) == Status::ok, "reverse response");
            rx.response(i, Status::ok);
        }
        rx.flush();
        if (!spare)
            for (u32 i = delivered; i < depth; ++i)
                calls[i] = receive(rx, i);
        rx.empty();
        for (auto token : calls)
            require(rx.loop.post_reply(token) == Status::ok, "reply after partial receive");
        rx.flush();
        for (u32 i = 0; i < depth; ++i)
            tx.response(i, Status::ok);
        tx.empty();
        require(!collect_stats().in_flight, "partial delivery lost a reply");
    }
}

void mixed_replies() {
    Channel c;
    ThreadRings tx(c.client, 0), rx(c.server, 1);
    const auto before = collect_stats();
    tx.post(c, 1);
    tx.post(c, 2);
    tx.wait();
    rx.flush();
    const auto first = rx.receive(c, 1).token();
    const auto second = rx.receive(c, 2).token();
    require(rx.loop.post_reply(second, Status::missing, payload(9)) == Status::ok &&
                rx.loop.post_reply(second) == Status::ok &&
                rx.loop.post_reply({~u64{}, ~u64{}}) == Status::ok &&
                rx.loop.post_reply(first, Status::ok, oversized) == Status::ok &&
                rx.loop.post_reply(first) == Status::ok,
            "submit mixed reply batch");
    rx.last_submission().memory = c.memory;
    rx.flush();
    tx.response(2, Status::missing, payload(9));
    tx.empty();
    rx.rejected(second, Status::denied);
    rx.rejected({~u64{}, ~u64{}}, Status::denied);
    rx.rejected(first, Status::invalid);
    rx.rejected(first, Status::invalid);
    rx.empty();

    // Failed replies need a completion credit. Drain the saturated CQ
    // before retrying the unconsumed reply submission.
    for (u32 i = 0; i < depth; ++i)
        require(rx.loop.post_reply({}) == Status::ok, "queue invalid reply");
    rx.flush();
    require(rx.loop.post_reply(second) == Status::ok && rx.loop.post_reply(first) == Status::ok,
            "retry reply after rejection");
    rx.flush();
    require(collect_stats().in_flight == 1, "reply passed a blocked submission");
    for (u32 i = 0; i < depth; ++i)
        rx.rejected({}, Status::denied);
    rx.flush();
    rx.rejected(second, Status::denied);
    rx.empty();
    tx.response(1, Status::ok);
    tx.empty();
    require(!collect_stats().in_flight && collect_stats().submissions == before.submissions + 2 &&
                collect_stats().replies == before.replies + 2,
            "rejected replies changed counters");
}

void invalid_submissions() {
    Channel c({2 * depth + 1});
    ThreadRings tx(c.client, 0);
    const auto before = collect_stats();
    tx.sq.tail = depth + 1;
    require(enter(tx.thread, false, 0) == Status::invalid, "impossible producer distance");
    tx.sq.tail = 0;
    tx.sq.consumed = 1;
    require(enter(tx.thread, false, 0) == Status::invalid, "over-consumption");
    tx.sq.consumed = 0;
    require(
        tx.loop.post(c.port, cookie(1), oversized).has_value() &&
            tx.loop.post(c.memory, cookie(2), {}).has_value() &&
            tx.loop.post(c.port, cookie(3), {}, c.memory, Rights::write).has_value() &&
            tx.loop.post(c.port, cookie(4), {}, c.memory, Rights::read | Rights::send).has_value(),
        "post malformed requests");
    tx.post(c, 5);
    tx.last_submission().token = {1, 1};
    tx.flush();
    tx.response(1, Status::invalid);
    for (u32 i = 2; i <= 4; ++i)
        tx.response(i, Status::denied);
    tx.response(5, Status::invalid);
    require(collect_stats().submissions == before.submissions + 5 && !collect_stats().in_flight &&
                count_handles() == before.handles,
            "invalid submission side effects");

    auto &region = *c.client.lookup(c.memory)->region;
    while (c.server.grant(region, Rights::read)) {
    }
    const auto refs = region.refs;
    tx.post(c, 6, true);
    tx.flush();
    tx.response(6, Status::limit);
    require(!collect_stats().in_flight && region.refs == refs, "failed grant leaked a reference");
}

// Compare mixed senders against a FIFO with cancellation before and after
// delivery. Reply order is independent of request order.
void mixed_senders() {
    struct Call {
        u32 sender, id;
        bool attach;
        Handle grant{};
        ReplyToken token{};
    };

    std::minstd_rand random(0x5843);
    for (unsigned round = 0; round < 256; ++round) {
        Channel c;
        ThreadRings a(c.client, 1), b(c.client, 2), rx(c.server, 0);
        ThreadRings *senders[]{&a, &b};
        const auto before = collect_stats();
        const auto count = 1 + random() % depth;
        std::array<Call, depth> storage{};
        auto batch = std::span(storage).first(count);
        const auto cancel_early = random() % 3;
        const auto cancel_late = random() % 3;
        u32 active = 0, grants = 0, replies = 0;
        for (auto &call : batch) {
            call = {u32(random() % 2), u32(random()), bool(random() & 1)};
            auto &tx = *senders[call.sender];
            tx.post(c, call.id, call.attach);
            tx.flush();
            if (call.sender != cancel_early) {
                ++active;
                grants += call.attach;
            }
        }
        if (cancel_early < 2)
            abandon(senders[cancel_early]->thread);
        require(collect_stats().in_flight == active && count_handles() == before.handles + grants,
                "queued cancellation disagrees with model");
        rx.flush();
        for (auto &call : batch) {
            if (call.sender == cancel_early)
                continue;
            const auto event = rx.receive(c, call.id);
            call.grant = event.memory;
            call.token = event.token();
        }
        rx.empty();
        if (cancel_late < 2)
            abandon(senders[cancel_late]->thread);
        std::shuffle(batch.begin(), batch.end(), random);
        for (const auto &call : batch) {
            if (call.sender == cancel_early)
                continue;
            require(bool(call.grant) == call.attach &&
                        (!call.attach || c.server.close(call.grant) == Status::ok),
                    "delivered grant disappeared");
            const auto status = respond(c.server, call.token, Status::ok, {});
            if (call.sender == cancel_late) {
                require(status == Status::denied, "late cancellation left a valid token");
            } else {
                require(status == Status::ok, "live token rejected");
                senders[call.sender]->response(call.id, Status::ok);
                ++replies;
            }
        }
        a.empty();
        b.empty();
        require(!collect_stats().in_flight && count_handles() == before.handles &&
                    collect_stats().submissions == before.submissions + count &&
                    collect_stats().replies == before.replies + replies,
                "mixed sender counters disagree with model");
    }
}

// Keep the frozen SQ prefix on its originating CPU across failed attempts.
// Both process claims must survive the block and wake, just as in transfer().
void route(ThreadRings &endpoint, bool block, Thread *wake) {
    const EventWait wait{block ? EnterMode::wait : EnterMode::flush, 7};
    auto batch = prepare(endpoint.thread, wait);
    for (unsigned attempt = 0; attempt < 100000; ++attempt, std::this_thread::yield()) {
        Participation participant(batch.owners);
        if (!participant)
            continue;
        auto exchange = batch.try_route(participant);
        if (!exchange) {
            require(exchange.error() == Status::busy, "uniform batch required ordered admission");
            continue;
        }
        require(exchange->action == (block ? EventAction::block : EventAction::complete) &&
                    exchange->wake == wake && endpoint.cq.submitted == endpoint.sq.tail,
                "incorrect exchange or partial admission");
        if (block)
            batch.wait.block(endpoint.thread);
        if (wake)
            wake->unblock(0);
        return;
    }
    require(false, "route never made progress");
}

static_assert(Deadline{}.remaining_ns(234) == forever);
static_assert(monotonic::ceil_ms(1) == 1);
static_assert(monotonic::ceil_ms(monotonic::ms) == 1);
static_assert(monotonic::ceil_ms(forever) == forever);
static_assert(Deadline::at_ns(81).remaining_ns(80) == 1);
static_assert(Deadline::at_ns(81).remaining_ns(82) == 0);

// A binding may change while the batch is frozen. A failed
// attempt leaves the same bytes for ordered validation and publication.
bool attempt(PendingBatch &batch) {
    Participation participant(batch.owners);
    require(bool(participant), "unexpected writer in frozen route");
    auto outcome = batch.try_route(participant);
    if (!outcome) {
        require(outcome.error() == Status::unsupported, "unexpected rejection");
        return false;
    }
    require(!outcome->wake && outcome->action == EventAction::complete, "extra waiter");
    return true;
}

void retry_ordered(PendingBatch &batch) {
    TaskGuard state;
    require(batch.enter(state) == Status::ok, "frozen fallback");
}

void outbox_lifetime() {
    const auto before = metadata_pages.load();
    {
        Queue queue{};
        Submissions sq{};
        Completions cq{};
        {
            MetadataBudget none(0);
            require(!queue.install(&sq, &cq) && !queue.sq && !queue.cq && !queue.outbox,
                    "published a queue without storage");
        }
        require(queue.install(&sq, &cq) && metadata_pages.load() == before + 1,
                "incorrect outbox charge after retry");
    }
    require(metadata_pages.load() == before, "outbox leaked on draft destruction");

    Channel channel;
    ThreadRings rx(channel.server, 1);
    const auto started = metadata_pages.load();
    {
        ThreadRings tx(channel.client, 0);
        MetadataBudget none(0);
        for (unsigned i = 0; i < depth; ++i)
            tx.post(channel, i);
        route(tx);
        auto &queue = tx.thread.queue;
        const auto &mailbox = channel.server.endpoint.mailbox;
        auto *request = mailbox.unread;
        require(mailbox.waiting == depth && queue.reserved == depth &&
                    metadata_pages.load() == started + 1,
                "queued publication allocated storage");
        for (unsigned i = 0; i < depth; ++i) {
            const auto slot = request ? unsigned(request - queue.pending) : depth;
            require(slot < depth && request->delivery &&
                        reinterpret_cast<u8 *>(request->delivery) ==
                            vm::direct(queue.outbox.get()) + slot * sizeof(Event) &&
                        request->delivery->token() ==
                            ReplyToken{request->origin->id, request->correlation},
                    "queued event outside its source credit");
            request = request->links.next;
        }
        require(!request, "inbox exceeded its occupied credits");
    }
    const auto &mailbox = channel.server.endpoint.mailbox;
    require(!mailbox.waiting && !mailbox.unread && !mailbox.active.first &&
                metadata_pages.load() == started,
            "abandonment left a link or page after retirement");
}

void sequence_limit() {
    Channel channel;
    ThreadRings tx(channel.client, 0), rx(channel.server, 1);
    auto &queue = tx.thread.queue;
    constexpr u64 last = ~u64{} / depth;
    tx.sq.tail = tx.cq.submitted = last - 1;
    tx.post(channel, 1);
    tx.post(channel, 2);
    auto batch = prepare(tx.thread);
    require(!attempt(batch) && tx.cq.submitted == last - 1 && !queue.reserved,
            "near-overflow batch partially committed");
    retry_ordered(batch);
    tx.response(2, Status::limit);
    route(rx);
    const auto token = rx.receive(channel, 1).token();
    require(token.value / depth == last && token.origin == tx.thread.id &&
                respond(channel.server, token, Status::ok, {}) == Status::ok,
            "final sequence was unusable");
    tx.response(1, Status::ok);
    tx.post(channel, 3);
    tx.flush();
    tx.response(3, Status::limit);
    require(tx.cq.submitted == last + 2 && !queue.reserved, "exhausted sequence wrapped");
}

void subject_lifetime() {
    constexpr auto denied = std::unexpected(Status::denied);
    constexpr auto conflict = std::unexpected(Status::conflict);
    SubjectSequence tail(SubjectSequence::last - 1);
    const auto final = tail.issue();
    require(final == Subject{SubjectSequence::last} &&
                Admission{*final, Consent::issue}.subject() == *final &&
                tail.issue() == std::unexpected(Status::limit),
            "subject serial truncated or recycled");

    Channel c;
    FixtureProcess root{}, draft{};
    root.authority_kind = Process::Authority::initial;
    root.life = Life::running;
    const auto system = issued(root.root_authority());
    const auto issuer = issued(c.server.delegate(root, system, Rights::issue_subject));
    require(root.close(system) == Status::ok && !c.server.authorized(issuer, Rights::launch) &&
                !c.server.authorized(issuer, Rights::manage),
            "issuer acquired other system rights");
    const auto query = [&](ReplyToken token) {
        TaskGuard state;
        return request_subject(c.server, token, state);
    };
    const auto prepare_revision = [&] {
        TaskGuard state;
        state.acquire(Owner{c.server});
        return reserve_subject(c.server, issuer);
    };
    const auto issue = [&](ReplyToken token, Subject expected) {
        auto next = prepare_revision();
        if (!next)
            return next;
        TaskGuard state;
        return issue_subject(c.server, issuer, token, expected, *next, state);
    };
    ThreadRings rx(c.server, 1);
    ReplyToken retired, initial;
    {
        ThreadRings tx(c.client, 0);
        const auto post = [&](u32 id, Consent consent) {
            auto result = tx.loop.post({c.port, consent}, cookie(id), payload(id));
            require(result.has_value(), "subject admission");
            return *result;
        };

        rx.wait();
        post(1, Consent::issue);
        route(tx, false, &rx.thread);
        const auto first = rx.receive(c, 1).token();
        initial = first;
        require(query(first) == Subject{} && issue(first, {1}) == conflict,
                "unassigned admission or stale expectation");
        {
            TaskGuard state;
            require(request_subject(c.client, first, state) == denied &&
                        issue_subject(c.server, {}, first, {}, {}, state) == denied &&
                        launch_consent(c.server, draft, first, state) == denied,
                    "wrong receiver, issuer or consent");
        }

        post(2, Consent::issue);
        post(3, Consent::launch);
        post(4, Consent::none);
        auto frozen = prepare(tx.thread);
        tx.last_submission().consent = Consent::issue;
        tx.last_submission().port = {};
        require(attempt(frozen), "late SQ edit affected the frozen prefix");
        auto unread = c.server.endpoint.mailbox.unread->delivery->token();
        require(query(unread) == denied && issue(unread, {}) == denied,
                "unread credit exposed sender");
        auto revision = issue(first, {});
        require(revision && *revision && c.client.subject == *revision &&
                    query(first) == Subject{} && issue(first, *revision) == denied,
                "issue changed admission or reused consent");
        route(rx);
        const auto old = rx.receive(c, 2).token();
        const auto stale = rx.receive(c, 3).token();
        const auto ordinary = rx.receive(c, 4).token();
        require(query(old) == Subject{} && issue(old, {}) == conflict &&
                    issue(old, *revision) == conflict && issue(ordinary, {}) == denied,
                "queued operation crossed a revision or gained consent");
        {
            TaskGuard state;
            require(launch_consent(c.server, draft, stale, state) == conflict,
                    "changed sender delegated a stale launch");
        }

        auto ticket = post(5, Consent::launch);
        tx.flush();
        rx.flush();
        const auto launch = rx.receive(c, 5).token();
        require(query(launch) == revision, "ordered admission lost revision");
        {
            TaskGuard state;
            auto permit = launch_consent(c.server, draft, launch, state);
            require(permit && state.contains(Owner{c.client}) && state.contains(Owner{draft}) &&
                        state.contains(Owner{c.server}) && (*permit)->subject() == *revision,
                    "launch left a process unprotected");
            (*permit)->consume();
            require(launch_consent(c.server, draft, launch, state) == denied,
                    "delegated launch repeated");
        }
        require(query(launch) == revision && cancel_request(tx.thread, ticket) == Status::ok &&
                    query(launch) == denied,
                "cancellation retained admission");

        post(6, Consent::issue);
        post(7, Consent::issue);
        route(tx);
        route(rx);
        const auto a = rx.receive(c, 6).token(), b = rx.receive(c, 7).token();
        std::barrier start(2);
        Result<Subject> other;
        std::jthread sender([&] {
            start.arrive_and_wait();
            other = issue(a, *revision);
        });
        start.arrive_and_wait();
        const auto one = issue(b, *revision);
        sender.join();
        require((one == conflict) != (other == conflict) &&
                    (one ? one : other) == c.client.subject && c.client.subject != *revision &&
                    query(a) == revision && query(b) == revision,
                "competing issuers did not commit exactly once");
        require(respond(c.server, first, Status::ok, {}) == Status::ok && query(first) == denied,
                "reply retained provenance");
        retired = b;
    }
    c.client.id += u64{1} << 32;
    ThreadRings replacement(c.client, 0);
    replacement.post(c, 9);
    replacement.last_submission().consent = Consent::issue;
    replacement.flush();
    rx.flush();
    const auto current = rx.receive(c, 9).token();
    require(current.value == initial.value && current.origin != initial.origin &&
                query(initial) == denied && query(retired) == denied &&
                issue(initial, c.client.subject) == denied && query(current) == c.client.subject,
            "sender exit or generation reuse revived admission");

    require(c.server.close(issuer) == Status::ok, "close issuer");
    c.server.handles.next = HandleTable::stripe(HandleTable::index(issuer));
    const auto reused = issued(make_port(c.server, PortMode::detached));
    require(HandleTable::index(reused) == HandleTable::index(issuer) && issuer != reused,
            "issuer slot was not recycled");
    require(issue(current, c.client.subject) == denied, "recycled issuer retained authority");
    replacement.post(c, 8);
    replacement.last_submission().consent = Consent(3);
    replacement.flush();
    replacement.response(8, Status::invalid);
}

enum class Withdrawal { cancel, abandon };

// A receiver can dequeue while withdrawal waits for its process gate.
// Only after covering both owners can withdrawal decide who owns the grant.
void withdraw_in_delivery(Withdrawal reason, bool dequeue) {
    Channel c;
    ThreadRings tx(c.client, 0), rx(c.server, 1);
    const auto before = count_handles();
    tx.post(c, 1, true);
    route(tx);
    require(c.client.close(c.memory) == Status::ok && Region::count() == 1 &&
                count_handles() == before,
            "mailbox lost the last grant reference");
    const Ticket ticket{tx.cq.submitted, tx.thread.id};
    std::latch draining(1);
    std::jthread writer;
    {
        auto batch = prepare(rx.thread);
        Participation reader(batch.owners);
        require(bool(reader), "receive admission");
        writer = std::jthread([&] {
            host_cpu = 1;
            auto observation = watch_frames({Owner{c.client}, Owner{c.server}});
            on_wait = &draining;
            if (reason == Withdrawal::abandon)
                abandon(tx.thread);
            else
                require(cancel_request(tx.thread, ticket) == Status::ok, "cancel queued grant");
            require(!on_wait, "withdrawal failed to drain receiver");
        });
        draining.wait();
        if (dequeue) {
            require(batch.try_route(reader).has_value(), "receive while draining");
        }
    }
    writer.join();
    if (reason == Withdrawal::cancel)
        tx.response(1, Status::cancelled);
    tx.empty();
    if (dequeue) {
        const auto event = rx.receive(c, 1);
        require(count_handles() == before && Region::count() == 1 &&
                    c.server.close(event.memory) == Status::ok,
                "withdrawal revoked delivered grant");
    }
    rx.empty();
    require(!c.server.endpoint.mailbox.waiting && count_handles() == before - 1 &&
                !Region::count() && !tx.thread.queue.reserved && !collect_stats().in_flight,
            "withdrawal leaked grant or credit");
}

void crossing_peers() {
    Channel c;
    FixtureProcess third{}, idle{};
    third.id = 31;
    third.life = Life::running;
    const auto local = make_port(third, PortMode::bound);
    require(bool(local), "third listener");
    const auto send = issued(c.client.grant(*third.endpoint.listener, c.badge, Rights::send));
    const auto back = issued(third.grant(*c.server.endpoint.listener, c.badge, Rights::send));
    const auto forward = issued(c.server.grant(*third.endpoint.listener, c.badge, Rights::send));
    require(send && back && forward, "crossing grants");
    ThreadRings tx(c.client, 0), worker(c.server, 1), side(third, 2);
    const auto check = [&](const TaskGuard &state, Process &caller) {
        require(state.contains(Owner{caller}) && !state.contains(Owner{idle}),
                "lost caller or acquired unrelated process");
    };

    // Drive the same mixed prefix through both entry paths. Arm both
    // receivers so applying individual entries must also post the wakes.
    for (const bool claimed : {false, true}) {
        const auto apply = [claimed](PendingBatch batch) {
            if (claimed)
                require(attempt(batch), "mixed route fell back to ordered admission");
            else
                retry_ordered(batch);
        };
        worker.wait();
        side.wait();
        tx.post(c, 10);
        require(tx.loop.post(send, cookie(11), payload(11)).has_value(), "second destination");
        auto requests = prepare(tx.thread);
        tx.last_submission().port = c.port;
        if (claimed) {
            for (auto *busy : {&third, &c.client}) {
                Participation held(Owner{*busy});
                Participation participant(requests.owners);
                require(held && (!participant ||
                                 requests.try_route(participant) == std::unexpected(Status::busy)),
                        "entered a contended mixed route");
                require(tx.cq.submitted + 2 == tx.sq.tail && !tx.thread.queue.reserved &&
                            worker.thread.phase == Phase::event &&
                            side.thread.phase == Phase::event,
                        "published part of an unclaimed batch");
            }
        }
        apply(requests);
        const auto first = worker.receive(c, 10).token();
        const auto second = side.receive(c, 11).token();
        tx.wait();
        require(side.loop.post(back, cookie(12), payload(12)).has_value(), "second origin");
        side.wait();
        worker.flush();
        const auto back_call = worker.pop(Kind::request);
        require(back_call.source == third.id && back_call.badge == c.badge &&
                    worker.loop.post_reply(first) == Status::ok &&
                    worker.loop.post(forward, cookie(13), payload(13)) &&
                    worker.loop.post_reply(back_call.token()) == Status::ok,
                "interleaved request and replies");
        apply(prepare(worker.thread));
        tx.response(10, Status::ok);
        const auto forwarded = side.pop(Kind::request);
        require(forwarded.source == c.server.id && forwarded.badge == c.badge &&
                    forwarded.message.op == 13,
                "wrong prepared destination");
        side.response(12, Status::ok);
        require(side.loop.post_reply(second) == Status::ok &&
                    side.loop.post_reply(forwarded.token()) == Status::ok,
                "two reply origins");
        apply(prepare(side.thread));
        tx.response(11, Status::ok);
        worker.response(13, Status::ok);
        require(!collect_stats().in_flight, "mixed completion retained a credit");

        // One free CQ credit can admit only the first destination.
        for (u32 i = 1; i < depth; ++i)
            require(tx.loop.post(c.memory, cookie(i), {}).has_value(), "denied port");
        tx.flush();
        tx.post(c, 14);
        require(tx.loop.post(send, cookie(15), payload(15)).has_value(), "deferred destination");
        apply(prepare(tx.thread));
        require(tx.cq.submitted + 1 == tx.sq.tail && tx.thread.queue.reserved == 1 &&
                    c.server.endpoint.mailbox.waiting == 1 && !third.endpoint.mailbox.waiting,
                "mixed route exceeded completion capacity");
        for (u32 i = 1; i < depth; ++i)
            tx.response(i, Status::denied);
        route(tx);
        route(worker);
        route(side);
        require(respond(c.server, worker.receive(c, 14).token(), Status::ok, {}) == Status::ok &&
                    respond(third, side.receive(c, 15).token(), Status::ok, {}) == Status::ok,
                "retry after partial submission");
        tx.response(14, Status::ok);
        tx.response(15, Status::ok);
    }

    // A second entry cannot borrow the first entry's send authority.
    tx.post(c, 16);
    require(tx.loop.post(c.memory, cookie(17), {}).has_value(), "mixed non-port submission");
    auto denied = prepare(tx.thread);
    tx.last_submission().port = send;
    {
        Participation participant(denied.owners);
        require(participant && !denied.try_route(participant) && !tx.thread.queue.reserved &&
                    !c.server.endpoint.mailbox.waiting,
                "unauthorized mixed route");
    }
    retry_ordered(denied);
    tx.response(17, Status::denied);
    route(worker);
    require(respond(c.server, worker.receive(c, 16).token(), Status::ok, {}) == Status::ok,
            "discarded valid neighbor");
    tx.response(16, Status::ok);

    // A memory grant after a claimable prefix forces an ordered retry.
    const auto handles = count_handles();
    require(tx.loop.post(send, cookie(2), payload(2)).has_value(), "mixed send");
    tx.post(c, 1, true);
    auto grants = prepare(tx.thread);
    require(!attempt(grants) && !third.endpoint.mailbox.waiting &&
                !c.server.endpoint.mailbox.waiting && handles == count_handles() &&
                !tx.thread.queue.reserved,
            "grant preflight had side effects");
    {
        TaskGuard state;
        require(grants.enter(state) == Status::ok, "mixed ordered send");
        check(state, c.client);
    }
    route(worker);
    require(worker.loop.post(forward, cookie(3), payload(3)).has_value(), "forward request");
    route(worker);
    {
        RetiredRegions retired;
        TaskGuard state;
        kernel::abandon(worker.thread, retired, state);
        check(state, c.server);
        require(!worker.thread.queue.reserved && third.endpoint.mailbox.waiting == 1,
                "abandon lost a neighboring delivery or kept a credit");
    }
    tx.response(1, Status::cancelled);
    route(side);
    require(respond(third, side.receive(c, 2).token(), Status::ok, {}) == Status::ok,
            "corrupted neighboring queue link");
    tx.response(2, Status::ok);

    tx.post(c, 4);
    route(tx);
    require(side.loop.post(back, cookie(5), {}).has_value(), "second origin");
    route(side);
    tx.post(c, 6);
    route(tx);
    std::latch draining(1);
    std::jthread writer;
    {
        Participation origin(Owner{third});
        require(bool(origin), "active origin admission");
        writer = std::jthread([&] {
            host_cpu = 1;
            RetiredRegions retired;
            TaskGuard state;
            on_wait = &draining;
            kernel::disconnect(c.server, retired, state);
            require(!on_wait, "disconnect failed to drain origin");
            check(state, c.server);
            const auto &box = c.server.endpoint.mailbox;
            require(!c.server.endpoint.listener && !box.active.first && !box.unread && !box.waiting,
                    "disconnect retained a binding or request");
        });
        draining.wait();
        Participation unrelated(Owner{idle});
        require(bool(unrelated), "disconnect blocked unrelated participant");
    }
    writer.join();
    tx.response(4, Status::peer_closed);
    side.response(5, Status::peer_closed);
    tx.response(6, Status::peer_closed);
    disconnect(third);
    require(c.client.close(send) == Status::ok && c.server.close(forward) == Status::ok &&
                third.close(back) == Status::ok && third.close(*local) == Status::ok,
            "crossing grant cleanup");
}

void closed_listener() {
    Channel c;
    FixtureProcess other{};
    other.life = Life::running;
    auto port = make_port(other, PortMode::bound);
    require(bool(port), "independent listener");
    const auto side = issued(c.client.grant(*other.endpoint.listener, c.badge, Rights::send));
    require(bool(side), "independent send right");
    ThreadRings tx(c.client, 0), rx(other, 1), original(c.server, 2);
    std::latch closed(1), release(1);
    std::jthread writer([&] {
        host_cpu = 1;
        TaskGuard control(Owner{c.server});
        closed.count_down();
        release.wait();
    });
    closed.wait();
    {
        forbidden_wait = "independent writer stalled on a closed listener";
        TaskGuard control(Owner{other});
        forbidden_wait = nullptr;
    }
    require(tx.loop.post(side, cookie(1), payload(1)).has_value(), "independent send");
    route(tx);
    route(rx);
    require(rx.loop.post_reply(rx.receive(c, 1).token()) == Status::ok, "independent reply");
    route(rx);
    tx.response(1, Status::ok);

    tx.post(c, 2, true);
    auto pending = prepare(tx.thread);
    {
        Participation participant(pending.owners);
        require(bool(participant), "refused unrelated owner");
        require(pending.try_route(participant) == std::unexpected(Status::busy) &&
                    participant.owners().contains(Owner{c.client}) &&
                    !participant.owners().contains(Owner{c.server}),
                "refusal lost ownership or entered a closed target");
    }
    require(tx.cq.submitted == 1 && !tx.thread.queue.reserved, "partial send on closure");
    release.count_down();
    writer.join();
    retry_ordered(pending);
    route(original);
    const auto call = original.receive(c, 2);
    require(tx.cq.submitted == 2 && c.server.close(call.memory) == Status::ok &&
                respond(c.server, call.token(), Status::ok, {}) == Status::ok,
            "retry after opening");
    tx.response(2, Status::ok);
    disconnect(other);
    require(c.client.close(side) == Status::ok && other.close(*port) == Status::ok,
            "independent release");
}

void rebound_port() {
    Channel c;
    FixtureProcess other{};
    other.life = Life::running;
    ThreadRings tx(c.client, 0), rx(other, 1);
    auto &port = *c.server.endpoint.listener;
    tx.post(c, 1, true);
    const auto handles = count_handles();
    auto batch = prepare(tx.thread);
    tx.last_submission().message = payload(7);
    port.publish(false);
    require(!attempt(batch) && !tx.cq.submitted && !collect_stats().in_flight &&
                count_handles() == handles,
            "delivery to hidden listener");
    c.server.endpoint.unbind(c.server);
    require(port.bind(other), "rebind");
    other.endpoint.listener = &port;
    port.publish(true);
    require(attempt(batch), "unexpected replacement owner");
    route(rx);
    const auto event = rx.receive(c, 1);
    require(tx.cq.submitted == 1 && other.close(event.memory) == Status::ok &&
                respond(other, event.token(), Status::ok, {}) == Status::ok,
            "replacement lost call or grant");
    tx.response(1, Status::ok);

    // Force ordered discovery to see the old gate, then rebind before
    // the sender can acquire it. The grant must follow the new binding.
    ThreadRings original(c.server, 2);
    tx.post(c, 3, true);
    TaskGuard targets;
    targets.acquire(Owner{other}, Owner{c.server});
    std::latch blocked(1);
    std::jthread sender([&] {
        host_cpu = 1;
        on_wait = &blocked;
        tx.flush();
        require(!on_wait, "sender skipped the old gate");
    });
    blocked.wait();
    other.endpoint.unbind(other);
    require(port.bind(c.server), "rebind during discovery");
    c.server.endpoint.listener = &port;
    port.publish(true);
    targets.reset();
    sender.join();
    route(original);
    const auto rerouted = original.receive(c, 3);
    require(!other.endpoint.mailbox.active.first && !other.endpoint.mailbox.waiting &&
                c.server.close(rerouted.memory) == Status::ok &&
                respond(c.server, rerouted.token(), Status::ok, {}) == Status::ok,
            "delayed send used an uncovered binding");
    tx.response(3, Status::ok);

    // Reissue the same slot with a different badge. A valid new handle
    // in the user's ring must never authorize the frozen old generation.
    tx.post(c, 2);
    auto stale = prepare(tx.thread);
    const auto i = HandleTable::index(c.port);
    require(c.client.close(c.port) == Status::ok, "release port generation");
    c.client.handles.next = HandleTable::stripe(i);
    const auto replacement = issued(c.client.grant(port, 99, Rights::send));
    require(replacement != c.port && HandleTable::index(replacement) == i, "port slot not reused");
    tx.last_submission().port = replacement;
    require(!attempt(stale) && tx.cq.submitted == 2, "stale badge reached target");
    retry_ordered(stale);
    tx.response(2, Status::denied);
    require(!c.server.endpoint.mailbox.waiting, "unearned request");
}

void reused_origin(bool same) {
    Channel c;
    FixtureProcess other{};
    other.life = Life::running;
    auto &owner = same ? c.client : other;
    const auto send = issued(owner.grant(*c.server.endpoint.listener, c.badge, Rights::send));
    require(bool(send), "replacement send capability");
    ThreadRings rx(c.server, 1), sibling(c.server, 2);
    std::optional<ThreadRings> old{std::in_place, c.client, 0};
    old->post(c, 1);
    route(*old);
    route(rx);
    const auto stale = rx.receive(c, 1).token();
    require(old->thread.queue.pending[0].correlation == stale.value, "missing initial request");
    require(rx.loop.post_reply(stale) == Status::ok, "late reply");
    auto pending = prepare(rx.thread);
    old.reset();
    require(!attempt(pending) && !rx.cq.submitted, "reply followed a retired origin");
    ThreadRings fresh(owner, 0);
    require(fresh.loop.post(send, cookie(2), {}).has_value(), "new call");
    {
        // Leave the pending reply's CPU scratch intact.
        host_cpu = 1;
        ScopeExit restore{[] { host_cpu = 0; }};
        route(fresh);
        route(sibling);
    }
    const auto token = sibling.pop(Kind::request).token();
    require(token.origin != stale.origin && token.value == stale.value &&
                fresh.thread.queue.pending[0].correlation == token.value && !attempt(pending) &&
                !rx.cq.submitted && collect_stats().in_flight == 1,
            "late reply completed a recycled slot");
    retry_ordered(pending);
    rx.rejected(stale, Status::denied);
    fresh.empty();
    require(respond(c.server, token, Status::ok, {}) == Status::ok &&
                owner.close(send) == Status::ok,
            "fresh reply after reuse");
    fresh.response(2, Status::ok);
}

// Exercise both delivery paths without duplicating the kernel's token
// layout. Every single-bit change must leave the outstanding call intact.
void reply_identity() {
    Channel c;
    ThreadRings tx(c.client, fixture_threads - 1), rx(c.server, 1);
    tx.post(c, 1);
    route(tx);
    route(rx);
    const auto token = rx.receive(c, 1).token();
    for (unsigned i = 0; i < 128; ++i) {
        auto altered = token;
        (i < 64 ? altered.origin : altered.value) ^= u64{1} << (i % 64);
        require(rx.loop.post_reply(altered) == Status::ok, "post altered token");
        auto batch = prepare(rx.thread);
        require(!attempt(batch), "accepted altered token");
        retry_ordered(batch);
        rx.rejected(altered, Status::denied);
        require(tx.thread.queue.reserved == 1 && !tx.cq.tail, "lost live request");
    }
    require(rx.loop.post_reply(token) == Status::ok, "post original token");
    route(rx);
    tx.response(1, Status::ok);
}

void wrong_recipient(bool mixed) {
    Channel c;
    FixtureProcess third{};
    third.life = Life::running;
    ThreadRings tx(c.client, 0), rx(c.server, 1), wrong(third, 2);
    constexpr unsigned rounds = 64;
    std::barrier phase(2);
    std::jthread dequeue([&] {
        host_cpu = 1;
        for (unsigned i = 0; i < rounds; ++i) {
            phase.arrive_and_wait();
            route(rx);
            phase.arrive_and_wait();
        }
    });
    for (unsigned i = 0; i < rounds; ++i) {
        tx.post(c, i);
        route(tx);
        const auto token = c.server.endpoint.mailbox.unread->delivery->token();
        require(wrong.loop.post_reply(token) == Status::ok, "wrong recipient probe");
        // Duplicate slots require per-entry rejection, even while the
        // real endpoint clears the delivery link.
        if (mixed)
            require(wrong.loop.post_reply(token) == Status::ok, "second wrong recipient probe");
        auto batch = prepare(wrong.thread);
        // The wrong server must check the target before inspecting the
        // delivery field. Only the real target protects that field.
        phase.arrive_and_wait();
        require(attempt(batch) == mixed, "unexpected wrong recipient route");
        if (!mixed)
            retry_ordered(batch);
        phase.arrive_and_wait();
        wrong.rejected(token, Status::denied);
        if (mixed)
            wrong.rejected(token, Status::denied);
        require(rx.receive(c, i).token() == token &&
                    respond(c.server, token, Status::ok, {}) == Status::ok,
                "lost real reply");
        tx.response(i, Status::ok);
    }
}

void exclusive_call(bool claimed) {
    Channel c;
    ThreadRings tx(c.client, 0), rx(c.server, 1);
    constexpr EventWait call{EnterMode::call, forever};
    const auto invoke = [&] { return enter(tx.thread, call); };
    const auto refuse = [&] {
        const auto before = tx.cq.submitted;
        {
            auto batch = prepare(tx.thread, call);
            Participation participant(batch.owners);
            require(!batch.try_route(participant), "claim took a busy ring");
        }
        require(invoke() == Status::busy && tx.cq.submitted == before, "accepted a busy call");
    };
    require(invoke() == Status::invalid, "empty call admitted");
    tx.post(c, 0);
    require(enter(tx.thread, {EnterMode::call, 0}) == Status::timeout && !tx.cq.submitted,
            "submitted an expired call");
    auto &first = tx.last_submission();
    first.action = SubmissionKind::reply;
    require(invoke() == Status::invalid && !tx.cq.submitted,
            "accepted a reply as a synchronous request");
    first.action = SubmissionKind::request;
    tx.flush();
    tx.post(c, 1);
    refuse(); // An older request is pending.
    rx.flush();
    require(respond(c.server, rx.receive(c, 0).token(), Status::ok, {}) == Status::ok,
            "older reply");
    refuse(); // Its response remains unread.
    tx.response(0, Status::ok);

    // A pending inbox hint must survive both routes. A later notification
    // cannot select this waiter even when it has spare completion space.
    c.client.endpoint.signal();
    if (claimed) {
        auto batch = prepare(tx.thread, call);
        Participation participant(batch.owners);
        auto delivery = batch.try_route(participant);
        require(delivery && delivery->action == EventAction::block && !delivery->wake,
                "claimed synchronous route");
        batch.wait.block(tx.thread);
    } else {
        c.client.endpoint.notifications = 2;
        require(invoke() == Status::ok, "ordered synchronous route");
    }
    c.client.endpoint.notifications |= 1;
    pump(c.client);
    require(tx.thread.phase == Phase::event && !tx.thread.wait_queue, "unrelated wake");
    tx.empty();
    route(rx);
    const auto token = rx.receive(c, 1).token();
    require(rx.loop.post_reply(token, Status::ok, payload(1)) == Status::ok, "reply");
    route(rx, false, &tx.thread);
    tx.response(1, Status::ok, payload(1));
    tx.empty();
    tx.flush();
    const auto pending = tx.pop(Kind::notification);
    require(pending.message.args[0] == (claimed ? 1u : 3u), "lost notification");

    // Model expiry while the reply credit is reserved. Either the reply
    // wins during timeout dispatch or cancellation publishes the terminal.
    const auto handles = count_handles();
    const auto timed = tx.loop.post(c.port, cookie(4), payload(4), c.memory);
    require(timed && enter(tx.thread, {EnterMode::call, 17}) == Status::ok &&
                tx.thread.phase == Phase::event && waits[0] == 17 && !tx.thread.wait_queue,
            "finite exclusive wait");
    tx.thread.unblock(i32(Status::timeout));
    if (claimed) {
        rx.flush();
        const auto request = rx.receive(c, 4);
        require(c.server.close(request.memory) == Status::ok &&
                    respond(c.server, request.token(), Status::ok, {}) == Status::ok,
                "racing reply");
    }
    require(cancel_request(tx.thread, *timed) == (claimed ? Status::missing : Status::ok) &&
                count_handles() == handles,
            "exclusive cancellation or grant cleanup");
    tx.response(4, claimed ? Status::ok : Status::cancelled);
    tx.empty();

    tx.post(c, 2);
    tx.post(c, 3);
    require(invoke() == Status::invalid && tx.cq.submitted + 2 == tx.sq.tail,
            "multi-entry call admitted");
}

void request_identity() {
    Channel c;
    ThreadRings tx(c.client, 0, ~u32{} - 1), rx(c.server, 1);
    auto first = tx.loop.post(c.port, 42, payload(1));
    auto second = tx.loop.post(c.port, 42, payload(2));
    require(first && second && first->sequence == ~u32{} && second->sequence == (1ull << 32) &&
                first->origin == tx.thread.id && second->origin == tx.thread.id &&
                tx.loop.pending_submission(*first) && !rx.loop.pending_submission(*first),
            "wrong ticket origin or sequence");
    route(tx);
    require(!tx.loop.pending_submission(*second), "admitted request still local");
    route(rx);
    const auto a = rx.receive(c, 1), b = rx.receive(c, 2);
    require(!a.ticket() && !b.ticket() && rx.loop.post_reply(b.token()) == Status::ok &&
                rx.loop.post_reply(a.token()) == Status::ok,
            "missing server tokens");
    route(rx);
    for (const auto expected : {*second, *first}) {
        const auto response = tx.pop(Kind::response);
        require(response.cookie == 42 && response.status == Status::ok && !response.token() &&
                    response.ticket() == expected,
                "duplicate cookie matched the wrong request");
    }

    // Reject invalid distances before narrowing them to the ring index.
    tx.sq.tail = tx.cq.submitted + (1ull << 32) + 1;
    require(enter(tx.thread, false, 0) == Status::invalid, "truncated submission distance");
    tx.sq.tail = tx.cq.submitted = ~u64{} - 1;
    auto last = tx.loop.post(c.memory, 42, {});
    require(last && last->sequence == ~u64{} &&
                tx.loop.post(c.port, 42, {}) == std::unexpected(Status::limit),
            "exhausted ticket reused");
    tx.flush();
    const auto rejected = tx.pop(Kind::response);
    require(rejected.status == Status::denied && rejected.ticket() == *last,
            "wrong ticket on rejection");
    tx.sq.tail = 0;
    require(enter(tx.thread, false, 0) == Status::invalid, "backwards producer wrapped");
    tx.empty();
}

void withdrawal() {
    Channel c;
    ThreadRings tx(c.client, 0), rx(c.server, 1);
    const auto handles = count_handles();
    auto post = [&](u32 id) {
        auto ticket = tx.loop.post(c.port, 7, payload(id), c.memory);
        require(ticket.has_value(), "submission for cancellation");
        return *ticket;
    };
    auto terminal = [&](Ticket expected, Status status) {
        const auto event = tx.pop(Kind::response);
        require(event.ticket() == expected && event.status == status && event.cookie == 7,
                "wrong terminal outcome");
    };

    const auto local = post(0);
    require(tx.loop.cancel(local) == Status::ok && tx.loop.cancel(local) == Status::missing &&
                tx.loop.pending_submission(local),
            "local withdrawal");
    route(tx);
    terminal(local, Status::cancelled);
    require(!c.server.endpoint.mailbox.waiting && !collect_stats().in_flight &&
                count_handles() == handles,
            "local cancellation left side effects");

    const auto first = post(1), middle = post(2), last = post(3);
    route(tx);
    require(cancel_request(tx.thread, Ticket{middle.sequence, rx.thread.id}) == Status::missing &&
                cancel_request(tx.thread, middle) == Status::ok &&
                cancel_request(tx.thread, middle) == Status::missing &&
                count_handles() == handles + 2 && c.server.endpoint.mailbox.waiting == 2,
            "withdrawal of a middle grant");
    terminal(middle, Status::cancelled);

    // Once delivered, even an unread grant belongs to the receiving process.
    route(rx);
    require(cancel_request(tx.thread, first) == Status::ok && count_handles() == handles + 2,
            "cancellation revoked an unread grant");
    auto a = rx.receive(c, 1), b = rx.receive(c, 3);
    require(c.server.close(a.memory) == Status::ok && c.server.close(b.memory) == Status::ok &&
                respond(c.server, a.token(), Status::ok, {}) == Status::denied &&
                rx.loop.post_reply(a.token()) == Status::ok &&
                rx.loop.post_reply(b.token()) == Status::ok,
            "late reply after delivery");
    rx.flush();
    rx.rejected(a.token(), Status::denied);
    rx.empty();
    require(cancel_request(tx.thread, last) == Status::missing, "overwrote a published reply");
    terminal(first, Status::cancelled);
    terminal(last, Status::ok);
    tx.empty();

    const auto replacement = post(4);
    tx.flush();
    require(c.client.close(c.memory) == Status::ok &&
                cancel_request(tx.thread, first) == Status::missing &&
                cancel_request(tx.thread, replacement) == Status::ok && !Region::count() &&
                !allocated,
            "final reservation drop or stale cancellation");
    terminal(replacement, Status::cancelled);
    tx.empty();
    tx.post(c, 5);
    tx.flush();
    const Ticket stranded{tx.cq.submitted, tx.thread.id};
    disconnect(c.server);
    require(cancel_request(tx.thread, stranded) == Status::missing,
            "cancellation after disconnect");
    tx.response(5, Status::peer_closed);
    tx.empty();
}

void cancellation_race() {
    Channel c;
    ThreadRings tx(c.client, 0), rx(c.server, 1);
    // A cancellation that found a matching slot can lose it while
    // waiting to cover the target. Discovery must be repeated.
    tx.post(c, 1);
    route(tx);
    route(rx);
    const auto token = rx.receive(c, 1).token();
    const Ticket ticket{tx.cq.submitted, tx.thread.id};
    TaskGuard receiver(Owner{c.server});
    std::latch blocked(1);
    std::jthread cancellation([&] {
        host_cpu = 1;
        on_wait = &blocked;
        require(cancel_request(tx.thread, ticket) == Status::missing && !on_wait,
                "late cancellation consumed a completed request");
    });
    blocked.wait();
    require(kernel::respond(c.server, token, Status::ok, {}, receiver) == Status::ok,
            "reply while cancelling");
    receiver.reset();
    cancellation.join();
    tx.response(1, Status::ok);
    tx.empty();

    constexpr auto rounds = 64u;
    std::barrier sync(2);
    std::jthread server([&] {
        host_cpu = 1;
        for (unsigned i = 0; i < rounds; ++i) {
            sync.arrive_and_wait();
            rx.flush();
            sync.arrive_and_wait();
        }
    });
    for (unsigned i = 0; i < rounds; ++i) {
        auto ticket = tx.loop.post(c.port, i, payload(i));
        require(ticket.has_value(), "post racing request");
        route(tx);
        route(rx);
        const auto token = rx.receive(c, i).token();
        require(rx.loop.post_reply(token) == Status::ok, "enqueue racing reply");
        sync.arrive_and_wait();
        const auto result = cancel_request(tx.thread, *ticket);
        sync.arrive_and_wait();
        const auto event = tx.pop(Kind::response);
        require(event.ticket() == *ticket, "racing reply ticket");
        if (result == Status::ok) {
            require(event.status == Status::cancelled, "lost cancellation");
            rx.rejected(token, Status::denied);
        } else {
            require(result == Status::missing && event.status == Status::ok, "lost reply");
        }
        tx.empty();
        rx.empty();
    }
}

void segmented_grants() {
    Channel c;
    ThreadRings tx(c.client, 0), rx(c.server, 1);
    auto &object = *c.client.lookup(c.memory)->region;
    constexpr unsigned segment = HandleTable::per_segment;
    Handle source{};
    {
        TaskGuard state;
        state.acquire(Owner{c.client}, Owner{c.server});
        for (unsigned i = 0; i < 2 * segment; ++i)
            source = issued(c.client.grant(object, Rights::memory_all));
        for (unsigned i = 1; i < segment; ++i)
            (void)issued(c.server.grant(object, Rights::read));
    }
    require(HandleTable::index(source) > 255 && c.server.handles.segments() == 1,
            "missing high-index source");
    const auto send = [&](u32 n) {
        require(tx.loop.post(c.port, cookie(n), payload(n), source, Rights::read).has_value(),
                "submit high-index attachment");
    };
    const auto refs = object.refs;
    {
        MetadataBudget none(0);
        send(90);
        auto batch = prepare(tx.thread);
        {
            Participation participant(batch.owners);
            require(participant && !batch.try_route(participant) && !tx.cq.submitted &&
                        !tx.thread.queue.reserved && object.refs == refs,
                    "unprovisioned route committed a grant");
        }
        retry_ordered(batch);
        tx.response(90, Status::no_memory);
        require(!collect_stats().in_flight && object.refs == refs,
                "ordered growth failure leaked a grant");
    }
    send(91);
    tx.flush();
    route(rx);
    auto event = rx.receive(c, 91);
    require(event.memory && HandleTable::index(event.memory) >= segment &&
                c.server.try_close_memory(event.memory) == Status::ok &&
                respond(c.server, event.token(), Status::ok, {}) == Status::ok,
            "ordered handle growth");
    tx.response(91, Status::ok);

    // Leave exactly one free slot in the same stripe of three pages.
    // A batch can plan all three without allocating or taking a ticket.
    Handle holes[3]{};
    {
        RetiredRegions retired;
        TaskGuard state(Owner{c.server});
        for (unsigned i = 0; i < 2 * segment; ++i)
            (void)issued(c.server.grant(object, Rights::read));
        for (unsigned i = 0; i < 3; ++i) {
            const auto slot = i * segment + 1;
            holes[i] = HandleTable::encode(slot, c.server.handles[slot].generation);
            require(c.server.close(holes[i], retired, state) == Status::ok && !retired,
                    "opening cross-segment slots");
        }
    }
    MetadataBudget none(0);
    for (u32 i = 0; i < 3; ++i)
        send(i);
    route(tx);
    route(rx);
    for (u32 i = 0; i < 3; ++i) {
        const auto result = rx.receive(c, i);
        auto *cap = c.server.lookup(result.memory, Object::region);
        const auto slot = HandleTable::index(result.memory);
        require(slot % segment == 1 && slot / segment < 3 &&
                    !c.server.lookup(holes[slot / segment]) && cap && cap->region == &object &&
                    cap->rights == Rights::read &&
                    c.server.try_close_memory(result.memory) == Status::ok &&
                    respond(c.server, result.token(), Status::ok, {}) == Status::ok,
                "cross-segment transfer");
        tx.response(i, Status::ok);
    }
}

void rejected_grants() {
    constexpr unsigned quota = 3 * depth + 3;
    Channel c({quota});
    ThreadRings tx(c.client, 0, ~u32{} - 2), rx(c.server, 1);
    const auto reject = [&](PendingBatch &batch, Status expected) {
        const auto before = collect_stats();
        const auto head = tx.cq.submitted;
        {
            Participation participant(batch.owners);
            require(bool(participant), "admission refused");
            auto exchange = batch.try_route(participant);
            require(!exchange && exchange.error() == expected, "unexpected preflight result");
        }
        const auto after = collect_stats();
        require(before.handles == after.handles && before.ipc_grants == after.ipc_grants &&
                    !after.in_flight && !tx.thread.queue.reserved &&
                    !c.server.endpoint.mailbox.waiting && tx.cq.submitted == head &&
                    !c.server.endpoint.receivers.first,
                "partial grant publication");
        rx.empty();
    };
    const auto fallback = [](PendingBatch &batch) {
        TaskGuard state;
        require(batch.enter(state) == Status::ok, "ordered batch fallback");
    };

    // A failed nonblocking claim must not consume the frozen prefix.
    tx.post(c, 0, true);
    auto busy = prepare(tx.thread);
    {
        Guard source(c.client.handles.lock(c.memory));
        reject(busy, Status::busy);
    }
    {
        Guard held[HandleTable::count];
        for (unsigned b = 0; b < HandleTable::count; ++b)
            held[b].acquire(c.server.handles.bank(b).lock);
        reject(busy, Status::busy);
    }
    route(tx);
    route(rx);
    auto original = rx.receive(c, 0);
    require(respond(c.server, original.token(), Status::ok, {}) == Status::ok &&
                c.server.try_close_memory(original.memory) == Status::ok,
            "retry after busy bank");
    tx.response(0, Status::ok);

    // Closing a source after freezing the SQ cannot redirect a grant
    // to the new occupant of the same slot.
    tx.post(c, 8, true);
    auto stale = prepare(tx.thread);
    const auto old = c.memory;
    require(c.client.try_close_memory(old) == Status::ok, "retire frozen source");
    const auto replacement = c.client.memory(1);
    require(replacement && *replacement != old &&
                HandleTable::index(*replacement) == HandleTable::index(old),
            "reuse frozen source");
    c.memory = *replacement;
    reject(stale, Status::denied);
    fallback(stale);
    tx.response(8, Status::denied);

    // A less privileged record between two valid records must still
    // yield just its own error. An untrusted edit cannot change the copy.
    auto *object = c.client.lookup(c.memory)->region;
    auto limited = issued(c.client.grant(*object, Rights::read | Rights::transfer));
    require(bool(limited), "limited source");
    for (u32 i = 1; i <= 3; ++i) {
        tx.post(c, i, true);
        auto &item = tx.last_submission();
        item.memory = limited;
        if (i == 2)
            item.rights = Rights::read | Rights::write;
    }
    auto denied = prepare(tx.thread);
    reject(denied, Status::denied);
    tx.sq.entries[(tx.sq.tail - 2) % depth].rights = Rights::read;
    fallback(denied);
    tx.response(2, Status::denied);
    rx.flush();
    for (u32 id : {1u, 3u}) {
        auto event = rx.receive(c, id);
        auto *cap = c.server.lookup(event.memory, Object::region);
        require(cap && cap->rights == Rights::read && cap->region == object &&
                    !c.server.export_region(event.memory, Rights::read) &&
                    c.server.try_close_memory(event.memory) == Status::ok &&
                    respond(c.server, event.token(), Status::ok, {}) == Status::ok,
                "fallback granted extra rights");
        tx.response(id, Status::ok);
    }

    // Keep only a single free slot. A complete grant batch must fall
    // back, accepting one call and reporting limit for its neighbour.
    for (unsigned i = 0; i < quota - 2; ++i)
        require(bool(c.server.memory(1)), "fill grant table");
    tx.post(c, 4, true);
    tx.post(c, 5, true);
    auto limited_space = prepare(tx.thread);
    reject(limited_space, Status::limit);
    fallback(limited_space);
    tx.response(5, Status::limit);
    rx.flush();
    const auto one = rx.receive(c, 4);
    require(one.memory && c.server.try_close_memory(one.memory) == Status::ok &&
                respond(c.server, one.token(), Status::ok, {}) == Status::ok,
            "partial admission lost the available slot");
    tx.response(4, Status::ok);
    tx.empty();
    rx.empty();
}

void construction_grants() {
    FixtureProcess root{}, manager{}, child{};
    root.life = manager.life = child.life = Life::running;
    root.authority_kind = Process::Authority::initial;
    const auto system = issued(root.root_authority());
    constexpr auto denied = std::unexpected(Status::denied);
    require(manager.root_authority() == denied, "non-root mint");
    for (auto forbidden : {Rights::none, Rights::hardware, Rights::allocate_port, Rights::power,
                           Rights::launch | Rights::send, Rights::launch | Rights::issue_subject})
        require(manager.delegate(root, system, forbidden) == denied, "delegation ceiling");
    {
        MetadataBudget none(0);
        require(manager.delegate(root, system, Rights::manage) ==
                        std::unexpected(Status::no_memory) &&
                    manager.authority_kind == Process::Authority::none,
                "failed delegation changed process authority");
    }
    FixtureProcess launcher{}, issuer{}, denied_child{};
    launcher.life = issuer.life = Life::running;
    const auto launch =
        issued(launcher.delegate(root, system, Rights::launch | Rights::launch_issuer));
    const auto identity = issued(issuer.delegate(launcher, launch, Rights::issue_subject));
    require(!launcher.authorized(launch, Rights::issue_subject) &&
                issuer.authorized(identity, Rights::issue_subject) &&
                !issuer.authorized(identity, Rights::launch_issuer) &&
                denied_child.delegate(issuer, identity, Rights::issue_subject) == denied &&
                denied_child.delegate(launcher, launch, Rights::launch_issuer) == denied &&
                denied_child.delegate(launcher, launch, Rights::issue_subject | Rights::manage) ==
                    denied,
            "issuer launch grant escaped its ceiling");
    require(launcher.close(launch) == Status::ok && issuer.close(identity) == Status::ok,
            "issuer grant cleanup");
    const auto control = issued(manager.delegate(root, system, Rights::launch | Rights::manage));
    require(!manager.authorized(control, Rights::reserve) &&
                !manager.authorized(control, Rights::launch_for) &&
                !manager.authorized(control, Rights::issue_subject) &&
                child.delegate(manager, control, Rights::manage) == denied &&
                root.close(system) == Status::ok &&
                child.delegate(root, system, Rights::manage) == denied &&
                manager.authorized(control, Rights::manage),
            "delegation lifetime");

    const auto source = issued(root.memory(1));
    Handle shared{};
    require(manager.inherit(root, {source, Rights::read | Rights::transfer, 0}, shared) ==
                    Status::ok &&
                root.close(source) == Status::ok,
            "delegate shared memory");
    for (u32 i = 0; i <= u32(Rights::memory_all); ++i) {
        const auto rights = Rights(i);
        const bool allowed = rights == Rights::read || rights == (Rights::read | Rights::transfer);
        Handle out{};
        const auto rc = child.inherit(manager, {shared, rights, 0}, out);
        require((rc == (allowed ? Status::ok : Status::denied)) && bool(out) == allowed &&
                    bool(manager.export_region(shared, rights)) == allowed,
                "memory attenuation");
        if (allowed)
            require(child.lookup(out)->rights == rights && child.close(out) == Status::ok,
                    "copied memory rights");
    }
    constexpr auto bind = Rights::send | Rights::transfer | Rights::bind;
    const auto port = issued(make_port(root, PortMode::detached));
    Handle listener{}, send{}, refused{};
    require(manager.inherit(root, {port, bind, 1}, refused) == Status::denied &&
                manager.inherit(root, {port, bind, 0}, listener) == Status::ok &&
                child.inherit(manager, {listener, bind, 0}, refused) == Status::denied &&
                child.inherit(manager, {shared, Rights::read, 1}, refused) == Status::denied &&
                child.inherit(manager, {listener, Rights::send, 17}, send) == Status::ok &&
                child.lookup(send)->badge == 17 &&
                root.inherit(child, {send, Rights::send, 2}, refused) == Status::denied && !refused,
            "port mint or delegation");
    require(root.close(port) == Status::ok && manager.close(listener) == Status::ok &&
                manager.close(shared) == Status::ok && manager.close(control) == Status::ok &&
                child.close(send) == Status::ok && !count_handles() && !Region::count(),
            "constructed grant leaked");
}

void grant_lifetimes() {
    for (bool cancel : {false, true}) {
        Channel c;
        ThreadRings tx(c.client, 0), rx(c.server, 1);
        Handle sources[depth]{};
        const auto pages = [](u32 i) { return i < 4 ? 1u : i + 1; };
        const auto rights = [](u32 i) {
            return i == 3 ? Rights::read | Rights::write : Rights::read;
        };
        for (u32 i = 0; i < depth; ++i) {
            if (i < 4)
                sources[i] = c.memory;
            else {
                auto memory = c.client.memory(pages(i));
                require(memory.has_value(), "mixed source regions");
                sources[i] = *memory;
            }
            require(tx.loop.post(c.port, cookie(i), payload(i), sources[i], rights(i)).has_value(),
                    "mixed rights submission");
        }
        // A busy first bank cannot stall a different bank with free slots.
        {
            Guard held(c.server.handles.bank(0).lock);
            route(tx, true);
        }
        require(c.server.endpoint.mailbox.waiting == depth, "queued batch size");
        for (u32 i = 3; i < depth; ++i)
            require(c.client.try_close_memory(sources[i]) == Status::ok, "last source close");
        require(Region::count() == depth - 3, "mailbox lost a region");
        if (cancel) {
            disconnect(c.server);
        } else {
            route(rx);
            for (u32 i = 0; i < depth; ++i) {
                const auto request = rx.receive(c, i);
                const auto *cap = c.server.lookup(request.memory, Object::region);
                require(cap && cap->rights == rights(i) &&
                            cap->region->length == pages(i) * page_size &&
                            c.server.try_close_memory(request.memory) == Status::ok &&
                            rx.loop.post_reply(request.token()) == Status::ok,
                        "mixed grant corrupted or aliased");
            }
            route(rx, false, &tx.thread);
        }
        for (u32 i = 0; i < depth; ++i)
            tx.response(i, cancel ? Status::peer_closed : Status::ok);
        require(!Region::count() && !collect_stats().in_flight && count_handles() == 2,
                "last grant retained after completion or disconnect");
    }
}

enum class GrantOutcome { queued, direct, withdrawn };

void fork_grant(bool claimed, GrantOutcome outcome) {
    FixtureProcess parent{}, sender{}, child{};
    parent.life = sender.life = child.life = Life::running;
    auto listener = make_port(parent, PortMode::anonymous);
    require(listener.has_value(), "anonymous fork listener");
    {
        TaskGuard state(Owner{parent});
        require(sender.inherit_handles(parent) == Status::ok, "copy anonymous sender");
    }
    auto source = sender.memory(1);
    require(source.has_value(), "fork grant source");
    auto *region = sender.lookup(*source)->region;
    ThreadRings tx(sender, 0);
    Handle grant;
    const bool direct = outcome == GrantOutcome::direct;
    const bool withdraw = outcome == GrantOutcome::withdrawn;
    if (withdraw)
        for (unsigned i = 0; i < HandleTable::per_segment; ++i)
            if (i != HandleTable::index(*listener))
                parent.handles[i].generation = Capability::last_generation - 1;
    {
        ThreadRings sibling(parent, 1);
        if (direct)
            sibling.wait();
        require(tx.loop.post(*listener, cookie(1), {}, *source, Rights::memory_all).has_value(),
                "submit to fork listener");
        {
            TaskGuard state(Owner{parent});
            // Injection point for fork_process's VM clone window.
            state.unlocked(Owner{parent}, [&] {
                if (claimed)
                    route(tx, false, direct ? &sibling.thread : nullptr);
                else
                    tx.flush();
            });
            require(child.inherit_handles(parent) == Status::ok, "fork queued grant");
        }
        if (direct) {
            grant = sibling.cq.entries[0].memory;
            require(child.lookup(grant) && child.lookup(grant)->region == region &&
                        region->refs == 3 && count_handles() == 6,
                    "unread CQ grant missing from fork");
        } else {
            auto *queued = parent.endpoint.mailbox.unread;
            require(queued && queued->delivery && queued->delivery->memory,
                    "missing mailbox grant");
            grant = queued->delivery->memory;
            require(!parent.lookup(grant) && !parent.lookup(Handle{grant.value | (1ull << 63)}) &&
                        !parent.export_region(grant, Rights::read) &&
                        parent.map({.memory = grant}) == std::unexpected(Status::denied) &&
                        parent.try_close_memory(grant) == Status::denied &&
                        parent.close(grant) == Status::denied,
                    "reservation escaped before delivery");
            const auto index = HandleTable::index(grant);
            const auto bank = HandleTable::stripe(index);
            require(!child.lookup(grant) && region->refs == 2 && count_handles() == 5 &&
                        child.handles[index].generation == HandleTable::generation(grant),
                    "fork inherited a reservation or reset its generation");
            {
                RetiredRegions retired;
                TaskGuard state(Owner{child});
                child.handles.next = bank;
                auto fresh = issued(child.grant(*region, Rights::read));
                require(fresh && fresh != grant &&
                            (HandleTable::index(fresh) == index) == !withdraw,
                        "fork reused a stale or retired handle");
                require(child.close(fresh, retired, state) == Status::ok && !retired,
                        "close replacement grant");
            }
            if (withdraw) {
                disconnect(parent);
                parent.handles.next = bank;
                const auto replacement = issued(parent.grant(*region, Rights::read));
                require(!parent.lookup(grant) && HandleTable::index(replacement) != index &&
                            parent.close(replacement) == Status::ok,
                        "withdrawal recycled an exhausted generation");
            } else if (claimed)
                route(sibling);
            else
                sibling.flush();
        }
        if (!withdraw)
            require(sibling.cq.tail == 1 && sibling.cq.entries[0].memory == grant &&
                        parent.lookup(grant) && parent.lookup(grant)->region == region,
                    "sibling missed the grant");
    }
    tx.response(1, withdraw ? Status::peer_closed : Status::cancelled);
    require(!parent.lookup(grant) && bool(child.lookup(grant)) == direct &&
                region->refs == (direct ? 2u : 1u),
            "worker exit crossed the fork ownership boundary");
    if (direct)
        require(child.close(grant) == Status::ok, "release inherited grant");
    require(child.close(*listener) == Status::ok && sender.close(*source) == Status::ok &&
                sender.close(*listener) == Status::ok && parent.close(*listener) == Status::ok &&
                !count_handles() && !Region::count() && !allocated,
            "leaked fork grants");
}

void concurrent_port_replacement() {
    Channel c;
    ThreadRings tx(c.client, 0), rx(c.server, 1);
    auto &listener = *c.server.endpoint.listener;
    const auto before = collect_stats();
    const auto stale = c.port;
    const auto index = HandleTable::index(stale);
    tx.post(c, 1, true);

    // Construction can inspect a permanent locator before admission.
    // Alternate locator and destination changes so neither read can
    // rely on the other one having synchronized the replacement.
    constexpr unsigned rounds = 128;
    std::barrier phase(2);
    std::jthread churn([&] {
        host_cpu = 1;
        for (unsigned i = 0; i < rounds; ++i) {
            RetiredRegions retired;
            TaskGuard state;
            state.acquire(Owner{c.client}, Owner{c.server});
            phase.arrive_and_wait();
            if (i % 2) {
                listener.publish(false);
                listener.publish(true);
            } else {
                const auto previous = c.port;
                require(c.client.close(previous, retired, state) == Status::ok,
                        "retire send handle");
                c.client.handles.next = HandleTable::stripe(index);
                c.port = issued(c.client.grant(listener, c.badge, Rights::send));
                require(c.port && c.port != previous && c.port != stale &&
                            HandleTable::index(c.port) == index,
                        "replacement missed original slot");
            }
            phase.arrive_and_wait();
        }
    });
    std::optional<PendingBatch> frozen;
    for (unsigned i = 0; i < rounds; ++i) {
        phase.arrive_and_wait();
        frozen.emplace(prepare(tx.thread));
        Participation reader(frozen->owners);
        require(!reader, "entered a replacing sender");
        phase.arrive_and_wait();
    }
    churn.join();

    // Editing the SQ after freezing cannot authorize a retired generation.
    tx.last_submission().port = c.port;
    require(!attempt(*frozen) && !tx.cq.submitted && !tx.thread.queue.reserved &&
                !c.server.endpoint.mailbox.waiting && count_handles() == before.handles &&
                collect_stats().ipc_grants == before.ipc_grants,
            "retired handle committed a grant");
    retry_ordered(*frozen);
    tx.response(1, Status::denied);
    tx.post(c, 2, true);
    route(tx);
    route(rx);
    auto request = rx.receive(c, 2);
    require(c.server.close(request.memory) == Status::ok &&
                respond(c.server, request.token(), Status::ok, {}) == Status::ok,
            "fresh grant after replacement");
    tx.response(2, Status::ok);
    tx.empty();
    rx.empty();
    const auto after = collect_stats();
    require(!after.in_flight && after.handles == before.handles &&
                after.ipc_grants == before.ipc_grants + 1,
            "lost or duplicated replacement grant");
}

void concurrent_port_filter() {
    Channel c;
    ThreadRings tx(c.client, 0);
    // The next CPU will repeatedly reuse the first slot in its bank.
    // A bogus port index must never read a concurrently changing record.
    const auto wrong = HandleTable::encode(HandleTable::width, 1);
    require(tx.loop.post(wrong, cookie(8), {}).has_value(), "submit wrong object");
    auto batch = prepare(tx.thread);
    std::barrier phase(2);
    constexpr unsigned rounds = 1024;
    std::jthread churn([&] {
        host_cpu = 1;
        for (unsigned round = 0; round < rounds; ++round) {
            phase.arrive_and_wait();
            auto region = c.client.memory(1);
            require(region && HandleTable::index(*region) == HandleTable::index(wrong) &&
                        c.client.try_close_memory(*region) == Status::ok,
                    "port filter churn");
            phase.arrive_and_wait();
        }
    });
    for (unsigned round = 0; round < rounds; ++round) {
        Participation participant(batch.owners);
        require(bool(participant), "port filter admission");
        phase.arrive_and_wait();
        require(batch.try_route(participant) == std::unexpected(Status::unsupported),
                "wrong type reached a route");
        phase.arrive_and_wait();
    }
    churn.join();
    tx.flush();
    tx.response(8, Status::denied);
}

void concurrent_routes() {
    constexpr unsigned lanes = 4, rounds = 128;
    constexpr u32 badge = 0x716200;
    static_assert(lanes < fixture_cpus);
    const auto before = collect_stats();
    FixtureProcess clients[lanes]{}, servers[lanes]{};
    Handle listeners[lanes]{}, direct[lanes]{}, shared[lanes]{}, memory[lanes]{};
    ScopeExit release{[&] {
        for (unsigned i = 0; i < lanes; ++i) {
            disconnect(servers[i]);
            require(clients[i].try_close_memory(memory[i]) == Status::ok &&
                        clients[i].close(direct[i]) == Status::ok &&
                        clients[i].close(shared[i]) == Status::ok &&
                        servers[i].close(listeners[i]) == Status::ok,
                    "release concurrent ports");
        }
        require(count_handles() == before.handles, "concurrent port leak");
    }};
    std::optional<ThreadRings> senders[lanes], receivers[lanes], workers[lanes];
    for (unsigned i = 0; i < lanes; ++i) {
        clients[i].life = servers[i].life = Life::running;
        clients[i].id = i + 1;
        servers[i].id = lanes + i + 1;
        const auto port = make_port(servers[i], PortMode::bound);
        require(port.has_value(), "create concurrent listener");
        listeners[i] = *port;
        const auto region = clients[i].memory(i + 1);
        require(region.has_value(), "create concurrent grant");
        memory[i] = *region;
        require(clients[i].inherit(servers[i], {*port, Rights::send, badge + i}, direct[i]) ==
                        Status::ok &&
                    clients[i].inherit(servers[0], {listeners[0], Rights::send, badge + i},
                                       shared[i]) == Status::ok,
                "grant concurrent routes");
        senders[i].emplace(clients[i], i, ~u32{} - i);
        receivers[i].emplace(servers[i], lanes + i);
        workers[i].emplace(servers[0], 2 * lanes + i);
    }

    const auto baseline = count_handles();
    // Alternate plain, fully attached and mixed batches. Four senders
    // can each grant half a batch to the shared server without overflow.
    const auto attached = [](unsigned round, unsigned i) {
        return (round & 4) && (!(round & 1) || !(i & 1));
    };
    // Sample only this workload's gates. Their union must expose whole
    // transactions during concurrent send, drain and reply phases.
    ReplyToken previous[lanes][depth]{};
    const auto inspect = [&](bool all_sent = false) {
        static_assert(2 * lanes <= depth + 1);
        TaskGuard control;
        control.gather(Owner{clients[0]}, [&](auto include) {
            for (unsigned i = 0; i < lanes; ++i) {
                include(Owner{clients[i]});
                include(Owner{servers[i]});
            }
        });
        const auto sample = collect_stats();
        u64 reserved = 0, active = 0, queued = 0;
        for (unsigned i = 0; i < lanes; ++i) {
            const auto &q = senders[i]->thread.queue;
            require((!q.reserved || q.reserved == depth) &&
                        u64(q.reserved) + (q.cq->tail - q.consumed) <= depth,
                    "partial batch or overcommitted CQ");
            if (all_sent) {
                for (unsigned slot = 0; slot < depth; ++slot) {
                    const auto &r = q.pending[slot];
                    ReplyToken key{senders[i]->thread.id, r.correlation};
                    require(r.origin == &senders[i]->thread && key && key != previous[i][slot] &&
                                !q.available.contains(slot),
                            "invalid or reused reply token");
                    previous[i][slot] = key;
                }
            }
            reserved += q.reserved;
            const auto &box = servers[i].endpoint.mailbox;
            queued += box.waiting;
            unsigned unread = 0;
            bool suffix = false;
            for (auto *r = box.active.first; r; r = r->links.next) {
                suffix |= box.unread == r;
                unread += suffix;
                require(++active <= lanes * depth && r->correlation && r->target == &servers[i] &&
                            suffix == bool(r->delivery) &&
                            (!r->delivery ||
                             r->delivery->token() == ReplyToken{r->origin->id, r->correlation}),
                        "incomplete active request");
            }
            require(unread == box.waiting && bool(box.unread) == bool(unread),
                    "broken unread suffix");
        }
        require(!(queued % depth) && queued <= active && active == reserved &&
                    reserved == sample.in_flight &&
                    sample.submissions - before.submissions ==
                        sample.replies - before.replies + active,
                "control observed a partial batch");
        return std::pair{active, queued};
    };

    std::barrier phase(lanes + 1);
    std::jthread cpus[lanes];
    for (unsigned lane = 0; lane < lanes; ++lane) {
        cpus[lane] = std::jthread([&, lane] {
            host_cpu = lane + 1;
            auto &tx = *senders[lane];
            for (unsigned round = 0; round < rounds; ++round) {
                const bool fan_in = round % 2, wait = (round / 2) % 2;
                auto &rx = fan_in ? *workers[lane] : *receivers[lane];
                const auto port = fan_in ? shared[lane] : direct[lane];
                const auto id = [round](unsigned origin, unsigned i) {
                    return u32((round * lanes + origin) * depth + i);
                };
                if (!fan_in)
                    route(rx, true);
                for (unsigned i = 0; i < depth; ++i) {
                    const auto n = id(lane, i);
                    const auto grant = attached(round, i) ? memory[lane] : Handle{};
                    require(tx.loop.post(port, cookie(n), payload(n), grant).has_value(), "submit");
                }
                phase.arrive_and_wait();
                route(tx, wait, fan_in ? nullptr : &rx.thread);
                phase.arrive_and_wait();

                // All producers finish before the shared workers drain.
                // The first worker to claim the mailbox takes one full batch.
                phase.arrive_and_wait();
                if (fan_in)
                    route(rx);
                unsigned origin = lane;
                for (unsigned i = 0; i < depth; ++i) {
                    const auto event = rx.pop(Kind::request);
                    if (fan_in && !i)
                        origin = event.source - 1;
                    const auto expected = payload(id(origin, i));
                    require(origin < lanes && event.source == origin + 1 &&
                                event.badge == badge + origin && event.token() &&
                                bool(event.memory) == attached(round, i) && !event.cookie &&
                                event.status == Status::ok &&
                                !memcmp(&event.message, &expected, sizeof(expected)),
                            "interleaved batch or wrong sender");
                    if (event.memory) {
                        auto &server = *rx.thread.process;
                        {
                            Guard bank(server.handles.lock(event.memory));
                            auto *cap = server.lookup(event.memory, Object::region);
                            require(cap && cap->rights == Rights::read &&
                                        cap->region->length == (origin + 1) * page_size,
                                    "misdirected or overprivileged grant");
                        }
                        auto status = server.try_close_memory(event.memory);
                        if (status == Status::busy)
                            status = server.close(event.memory);
                        require(status == Status::ok, "concurrent grant close");
                    }
                    require(rx.loop.post_reply(event.token(), Status::ok, expected) == Status::ok,
                            "post concurrent reply");
                }
                rx.empty();
                phase.arrive_and_wait();
                route(rx, false, wait ? &senders[origin]->thread : nullptr);
                phase.arrive_and_wait();
                for (unsigned i = 0; i < depth; ++i) {
                    const auto n = id(lane, i);
                    tx.response(n, Status::ok, payload(n));
                }
                tx.empty();
            }
        });
    }

    for (unsigned round = 0; round < rounds; ++round) {
        phase.arrive_and_wait();
        inspect();
        phase.arrive_and_wait();
        const auto [active, queued] = inspect(true);
        const auto grants = attached(round, 0) ? lanes * depth / (1 + round % 2) : 0;
        require(active == lanes * depth && queued == (round % 2 ? active : 0) &&
                    count_handles() == baseline + grants,
                "incorrect mailbox occupancy");
        phase.arrive_and_wait();
        inspect();
        phase.arrive_and_wait();
        inspect();
        phase.arrive_and_wait();
        require(!inspect().first && count_handles() == baseline, "unreleased concurrent credits");
    }
    for (auto &cpu : cpus)
        cpu.join();
    const auto after = collect_stats();
    require(after.ipc_grants == before.ipc_grants + rounds * lanes * depth * 3 / 8 &&
                after.submissions == before.submissions + rounds * lanes * depth &&
                after.replies == before.replies + rounds * lanes * depth,
            "lost or duplicated concurrent submissions");
}
} // namespace

int main() {
    kernel::vm::Region::initialize(fixture_cpus);
    kernel::initialize_handles(fixture_cpus);
    kernel::initialize_ipc(fixture_cpus);
    kernel::check_devices(remaining_pages, metadata_pages);
    reuse_submissions();
    outbox_lifetime();
    sequence_limit();
    subject_lifetime();
    service_pressure();
    direct_delivery();
    last_grants();
    cancellation();
    mapping_pin();
    handle_limits();
    service_leases();
    table_growth();
    competing_growth();
    concurrent_handles();
    publication();
    private_endpoints();
    worker_exit();
    receiver_exit();
    timeout();
    saturated_inbox();
    disconnect_fan_in();
    backpressure();
    for (auto reason : {Withdrawal::cancel, Withdrawal::abandon})
        for (bool dequeue : {false, true})
            withdraw_in_delivery(reason, dequeue);
    crossing_peers();
    closed_listener();
    rebound_port();
    reused_origin(false);
    reused_origin(true);
    reply_identity();
    wrong_recipient(false);
    wrong_recipient(true);
    exclusive_call(false);
    exclusive_call(true);
    request_identity();
    withdrawal();
    cancellation_race();
    for (const bool split : {false, true}) {
        partial_delivery(false, split);
        partial_delivery(true, split);
    }
    rejected_grants();
    segmented_grants();
    construction_grants();
    grant_lifetimes();
    for (bool claimed : {false, true})
        for (auto outcome : {GrantOutcome::queued, GrantOutcome::direct, GrantOutcome::withdrawn})
            fork_grant(claimed, outcome);
    concurrent_port_filter();
    concurrent_port_replacement();
    mixed_replies();
    invalid_submissions();
    mixed_senders();
    concurrent_routes();
    require(!metadata_pages.load(), "leaked metadata pages");
    std::puts("IPC lifecycle checks passed");
}
