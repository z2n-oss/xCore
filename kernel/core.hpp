#pragma once
#include "arch/x86_64/platform.hpp"
#include "vm/vm.hpp"
#include "cap/handles.hpp"
#include "index/slots.hpp"
#include "task/lock.hpp"
#include "index/list.hpp"
#include "index/local.hpp"
#include <xc/abi.hpp>
#include <xc/archive.hpp>
#include <xc/memory.hpp>
#include <type_traits>
#include "log.hpp"

namespace kernel {
using namespace xc;
using namespace xc::abi;

constexpr unsigned max_processes = 32, max_threads = 96;
constexpr unsigned threads_per_process = 16;
constexpr usize inbox_size = depth * arch::max_cpus;

constexpr i64 result(Status status) {
    return i32(status);
}

// Signed machine words carry errors only at the syscall boundary.
template <class T> constexpr i64 encode(const Result<T> &outcome) {
    if (!outcome)
        return result(outcome.error());
    if constexpr (std::is_same_v<T, Handle>)
        return outcome->value;
    else
        return i64(*outcome);
}

struct Thread;
struct Process;

using vm::Region;
using vm::RetiredRegions;

enum class PortMode { detached, bound, anonymous };

struct Port {
    Process *server;
    u32 refs;
    bool published;
    bool anonymous;
};

struct Device {
    Resource range;
    u32 refs;
    Process *owner;
    Handle lease;
};

struct Delivery;

// Each accepted call belongs to one origin slot and the target's list of
// outstanding calls. Only requests still in the inbox hold a delivery.
struct Request {
    Thread *origin;
    Process *target;
    u64 token, cookie;
    Delivery *delivery;
    index::Links<Request> links;
};

struct Delivery {
    Event event;
    Request *request;
    index::Links<Delivery> links;
};

struct Mailbox {
    usize waiting{};
    index::List<Delivery> queued;
    index::List<Request> active;

    Event &enqueue(Request &r);
    void remove(Delivery &message);
};

struct Queue {
    Submissions *sq;
    Completions *cq;
    u32 consumed;
    u32 reserved;
    Slots<depth> available;
    Request pending[depth];
    bool refresh();
    bool room() const;
};

using Waiters = index::List<Thread>;

// Scheduled threads are either executing or waiting on exactly one CPU.
// Only that CPU moves a thread between its local queue and the registers.
enum class Phase : u8 { unused, scheduled, event, word, sleep, join, child, exited };

// Sleep belongs to a single CPU. A reply may arrive while that CPU
// enters or leaves sleep. Publish the reason and timer owner in one word
// so a stale deadline cannot observe parts of different waits.
class WaitState {
    u32 state_{arch::max_cpus << 8};

  public:
    struct Snapshot {
        Phase reason;
        unsigned owner, bucket;
    };

    Snapshot read() const {
        const u32 value = __atomic_load_n(&state_, __ATOMIC_ACQUIRE);
        return {Phase(value & 255), (value >> 8) & 255, value >> 16};
    }

    void publish(Phase reason, unsigned cpu = arch::max_cpus, unsigned bucket = 0) {
        __atomic_store_n(&state_, (bucket << 16) | (cpu << 8) | u32(reason), __ATOMIC_RELEASE);
    }

    operator Phase() const { return read().reason; }

    WaitState &operator=(Phase reason) {
        publish(reason);
        return *this;
    }
};

struct Thread {
    WaitState phase;
    bool assigned; // Live registers, a FIFO entry or a pending CPU post.
    Process *process;
    u32 id;
    u64 stack_base;
    u64 queue_base;
    Process *waiting_for;
    Waiters *wait_queue;
    index::Links<Thread> links;
    u32 cpu;
    u64 affinity;
    u64 word_pa;
    u64 word_va;
    u64 thread_pointer;
    Thread *joiner;
    i32 exit_status;
    arch::Frame frame;
    arch::Fpu fpu;
    Queue queue;

    void detach();
    void unblock(i64 value);
    void block(Phase reason, u64 timeout = forever, unsigned bucket = 0);
    bool install(u64 entry, u64 arg);
    bool install_rings(u64 address);
    void discard(TaskGuard &state);
};

enum class Life : u8 { unused, constructing, running, stopping, zombie };

struct Process {
    Life life;
    u32 id;
    bool supervisor;
    arch::IoRange io;
    u32 devices;
    u32 thread_count, live_threads;
    Slots<max_threads, false> members;
    index::Signals<max_threads> word_waits;
    TicketLock vm_lock{contention::Group::vm};
    vm::Space space;
    // A region edit requires scheduling ownership or local admission
    // plus its bank lock. Readers can pin an object with the lock alone.
    HandleTable handles;
    u64 startup;
    u64 stack_size;
    Process *parent;
    Thread *waiter;
    Slots<max_processes, false> children;
    u32 image;
    Port *listener;
    // Participants may only try these locks. Ordered control transactions
    // have already excluded all participants before touching this state.
    alignas(64) ClaimLock route_lock{contention::Group::route};
    // Keep a busy reader off the cache line shared by mailbox writers.
    alignas(64) Waiters receivers;
    u32 departures; // Counted once, at the boundary to Life::stopping.
    Mailbox mailbox;
    u32 interrupts;
    u64 notifications;
    bool incoming; // Conservative hint, cleared only after an empty receive.
    Event death;

    Capability *lookup(Handle handle, Object type = Object::none) {
        return handles.lookup(handle, type);
    }

    bool authorized(Handle handle, Rights rights);
    Handle authority();
    Handle grant(Device &device);
    [[nodiscard]] Result<Handle> claim(const Resource &resource);
    i64 use_device(Handle handle, Object kind, TaskGuard &state);
    Handle grant(Port &port, u32 badge, Rights rights);
    Handle grant(Region &region, Rights rights);
    Region *export_region(Handle handle, Rights rights);
    [[nodiscard]] Status try_close_memory(Handle handle);
    Status close(Handle handle);
    Status close(Handle handle, RetiredRegions &retired);
    Status inherit(Process &from, const Grant &grant, Handle &out);
    void inherit_handles(const Process &parent);
    [[nodiscard]] Result<Handle> memory(usize pages);
    [[nodiscard]] Result<u64> map(const MapRequest &request);
    void cancel_waits(u64 base, u64 length);
    void stop(TaskGuard &state, i32 code, const arch::Frame *fault = nullptr, u64 address = 0);
    void reclaim(TaskGuard &state);
    void reset(TaskGuard &state, RetiredRegions &retired);
};

extern Process processes[max_processes];
extern Thread threads[max_threads];
extern Process *supervisor;
void interrupt(unsigned line);
bool take_interrupt(Process &p, Event &event);
void release_device(Device &device, Process &p, Handle handle);
extern Statistics stats;
u32 peak_users();

void bootstrap(const boot::Info &info);
void configure_scheduler(abi::Clock &clock);
Process *find_process(u64 pid);
bool take_lifecycle(Event &event);
Thread *find_thread(Thread &self, u64 id);
[[nodiscard]] Result<u32> launch(Process *parent, const Launch &spec, TaskGuard &state);
[[nodiscard]] Result<u32> new_thread(Process &process, u64 entry, u64 argument, u64 affinity,
                                     TaskGuard &state);
[[nodiscard]] Result<u32> fork_process(Thread &caller, const arch::Frame &frame, TaskGuard &state);
i64 wait_process(Thread &caller, u64 pid);
void end_thread(Thread &thread, i32 status, TaskGuard &state);
void make_ready(Thread &thread);
void reconsider(Thread &thread);
void read_cpu_stats(Statistics &out);
void acquire_tasks(TaskGuard &state);
bool handle_control(Thread &thread, arch::Frame &frame, TaskGuard &state);
void handle_syscall(Thread &thread, arch::Frame &frame, TaskGuard &state);
void pump(Process &process);

struct RouteClaims {
    Claim server, client;

    void reset() {
        client.reset();
        server.reset();
    }
};

struct Exchange {
    Thread *wake{};
    bool block{};
    Status status{Status::ok};
};

enum class BatchKind : u8 { ordered, requests, grants, replies };

// A frozen prefix of this CPU's submission scratch space. Validation is
// reused when an opportunistic handoff falls back to ordered admission.
class PendingBatch {
    Thread &caller_;
    const Submission *items_;
    u32 head_, count_;
    BatchKind kind_{BatchKind::ordered};

  public:
    explicit PendingBatch(Thread &thread);

    bool transferable() const { return !count_ || kind_ != BatchKind::ordered; }

    [[nodiscard]] Result<Exchange> try_route(RouteClaims &claims, bool wait, u64 timeout);
    i64 enter(bool wait, u64 timeout, TaskGuard &state);
};

Statistics collect_stats();
u64 count_handles();
i64 respond(Process &server, u64 token, Status status, const Message &message);
void disconnect(Process &process, RetiredRegions &retired);
void abandon(Thread &thread, RetiredRegions &retired);
[[nodiscard]] Result<Handle> make_port(Process &process, PortMode mode);
} // namespace kernel
