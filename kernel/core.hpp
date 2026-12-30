#pragma once
#include "arch/x86_64/platform.hpp"
#include "vm.hpp"
#include <xc/abi.hpp>
#include <xc/archive.hpp>
#include <xc/memory.hpp>
#include "log.hpp"

namespace kernel {
using namespace xc;
using namespace xc::abi;

constexpr unsigned max_processes = 32, max_threads = 96, max_handles = 48, max_mappings = 48,
                   max_regions = 128, max_region_pages = 512;
constexpr unsigned threads_per_process = 16;
constexpr usize inbox_size = 16;

inline i64 result(Status status) {
    return i32(status);
}
struct Thread;
struct Process;

struct Region {
    u32 refs, count;
    u64 frames[max_region_pages];
    void retain();
    void drop();
};

struct Mapping {
    Region *region;
    u64 base;
};

struct Port {
    Process *server;
    u32 refs;
};

enum class Object : u8 { none, port, region };

struct Capability {
    u32 generation;
    Object kind;
    Rights rights;
    u32 badge;

    union {
        Region *region;
        Port *port;
    };

    void clear();
};

struct Request {
    Thread *origin;
    Process *target;
    u64 token, cookie;
    bool delivered;
};

struct Queue {
    Submissions *sq;
    Completions *cq;
    u32 consumed;
    u32 reserved;
    Request pending[depth];
    bool refresh();
    bool room() const;
    void publish(const Event &event);
};

enum class Phase : u8 { unused, runnable, executing, event, word, sleep, join, exited };

struct Thread {
    Phase phase;
    Process *process;
    u32 id;
    u32 slot;
    u32 cpu;
    u64 affinity;
    u64 order;
    u64 deadline;
    u64 word_pa;
    u64 word_va;
    Thread *joiner;
    i32 exit_status;
    arch::Frame frame;
    arch::Fpu fpu;
    Queue queue;

    void unblock(i64 value);
    void block(Phase reason, u64 timeout = forever);
    bool install(u64 entry, u64 arg);
    void discard();
};

enum class Life : u8 { unused, running, stopping, zombie };

struct Process {
    Life life;
    u32 id;
    bool supervisor, serial;
    u32 executing;
    u32 thread_count;
    vm::Space space;
    Capability handles[max_handles];
    Mapping mappings[max_mappings];
    Port *listener;
    Event inbox[inbox_size];
    u32 head, tail;
    bool interrupt_pending;
    Event death;

    Capability *lookup(Handle handle, Object type);
    Handle grant(Port &port, u32 badge);
    Handle grant(Region &region, Rights rights);
    Status close(Handle handle);
    Status inherit(Process &from, const Grant &grant, Handle &out);
    i64 memory(usize pages);
    i64 map(Handle handle, bool writable);
    Status unmap(u64 base);
    void stop(i32 code, const arch::Frame *fault = nullptr, u64 address = 0);
    void reclaim();
    void reset();
};

extern Process processes[max_processes];
extern Thread threads[max_threads];
extern Process *supervisor;
extern Process *serial_driver;
extern Statistics stats;
extern Region regions[max_regions];

void bootstrap(const boot::Info &info);
i64 launch(Process *parent, const Launch &spec);
i64 new_thread(Process &process, u64 entry, u64 argument, u64 affinity);
void end_thread(Thread &thread, i32 status);
void make_ready(Thread &thread);
void reschedule(unsigned cpu);
void handle_syscall(Thread &thread);
void pump(Process &process);
i64 enter(Thread &thread, bool wait, u64 timeout);
i64 respond(Process &server, u64 token, Status status, const Message &message);
void disconnect(Process &process);
void abandon(Thread &thread);
i64 make_port(Process &process, bool bind);
} // namespace kernel
