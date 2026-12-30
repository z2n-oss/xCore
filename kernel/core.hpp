#pragma once
#include "arch/x86_64/platform.hpp"
#include "vm.hpp"
#include "slots.hpp"
#include "index/list.hpp"
#include <xc/abi.hpp>
#include <xc/archive.hpp>
#include <xc/memory.hpp>
#include <type_traits>
#include "log.hpp"

namespace kernel {
using namespace xc;
using namespace xc::abi;

constexpr unsigned max_processes = 32, max_threads = 96, max_handles = 48;
constexpr unsigned threads_per_process = 16;
constexpr usize inbox_size = 16;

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

struct Port {
    Process *server;
    u32 refs;
    bool published;
};

struct Device {
    Resource range;
    u32 refs;
    Process *owner;
    Handle lease;
};

struct Capability {
    u32 generation;
    Object kind;
    Rights rights;
    u32 badge;

    union {
        Region *region;
        Device *device;
        Port *port;
    };

    void clear(Process &owner, u32 index);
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
    Slots<inbox_size> vacant;
    Delivery messages[inbox_size];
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

    // Construct in the completion page. Only the release store makes a
    // fully initialized event visible to its single user-mode consumer.
    template <class F> bool publish(F write) {
        if (!room())
            panic("IPC credit accounting");
        const u32 index = cq->tail;
        if (!write(cq->entries[index % depth]))
            return false;
        __atomic_store_n(&cq->tail, index + 1, __ATOMIC_RELEASE);
        return true;
    }

    void response(u64 cookie, Status status, const Message &message);
};

using Waiters = index::List<Thread>;

enum class Phase : u8 { unused, runnable, executing, event, word, sleep, join, child, exited };

struct Thread {
    Phase phase;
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
    void block(Phase reason, u64 timeout = forever);
    bool install(u64 entry, u64 arg);
    bool install_rings(u64 address);
    void discard(Guard &state);
};

enum class Life : u8 { unused, constructing, running, stopping, zombie };

struct Process {
    Life life;
    u32 id;
    bool supervisor;
    arch::IoRange io;
    u32 devices;
    u32 executing;
    u32 thread_count, live_threads;
    Slots<max_threads, false> members, word_waits;
    Waiters receivers;
    u32 word_wait_count;
    TicketLock vm_lock;
    vm::Space space;
    Capability handles[max_handles];
    Slots<max_handles> vacant;
    u64 startup;
    u64 stack_size;
    Process *parent;
    Thread *waiter;
    Slots<max_processes, false> children;
    u32 image;
    Port *listener;
    Mailbox mailbox;
    u32 interrupts;
    u64 notifications;
    bool incoming; // Conservative hint, cleared only after an empty receive.
    Event death;

    Capability *lookup(Handle handle, Object type = Object::none);
    bool authorized(Handle handle, Rights rights);
    Handle authority();
    Handle grant(Device &device);
    [[nodiscard]] Result<Handle> claim(const Resource &resource);
    i64 use_device(Handle handle, Object kind);
    Handle grant(Port &port, u32 badge, Rights rights);
    Handle grant(Region &region, Rights rights);
    Status close(Handle handle);
    Status inherit(Process &from, const Grant &grant, Handle &out);
    [[nodiscard]] Result<Handle> memory(usize pages);
    [[nodiscard]] Result<u64> map(const MapRequest &request);
    void cancel_waits(u64 base, u64 length);
    void stop(Guard &state, i32 code, const arch::Frame *fault = nullptr, u64 address = 0);
    void reclaim(Guard &state);
    void reset(Guard &state);
};

extern Process processes[max_processes];
extern Thread threads[max_threads];
extern Process *supervisor;
void interrupt(unsigned line);
bool take_interrupt(Process &p, Event &event);
void release_device(Device &device, Process &p, Handle handle);
extern Statistics stats;
extern TicketLock scheduler_lock;
u32 peak_users();

void bootstrap(const boot::Info &info);
void configure_scheduler();
Process *find_process(u64 pid);
bool take_lifecycle(Event &event);
Thread *find_thread(Thread &self, u64 id);
usize wake_waiters(Process &p, u64 va, u64 shared_pa, usize limit);
[[nodiscard]] Result<u32> launch(Process *parent, const Launch &spec, Guard &state);
[[nodiscard]] Result<u32> new_thread(Process &process, u64 entry, u64 argument, u64 affinity,
                                     Guard &state);
[[nodiscard]] Result<u32> fork_process(Thread &caller, const arch::Frame &frame, Guard &state);
i64 wait_process(Thread &caller, u64 pid);
void end_thread(Thread &thread, i32 status, Guard &state);
void make_ready(Thread &thread);
void reschedule(unsigned cpu);
void handle_syscall(Thread &thread, arch::Frame &frame, Guard &state);
void pump(Process &process);
i64 enter(Thread &thread, bool wait, u64 timeout);
i64 respond(Process &server, u64 token, Status status, const Message &message);
void disconnect(Process &process);
void abandon(Thread &thread);
[[nodiscard]] Result<Handle> make_port(Process &process, bool bind);
} // namespace kernel
