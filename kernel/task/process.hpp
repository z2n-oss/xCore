#pragma once
#include "cap/handles.hpp"
#include "index/local.hpp"
#include "ipc/state.hpp"
#include "limits.hpp"
#include "lock.hpp"
#include "wait.hpp"
#include "vm/vm.hpp"

namespace kernel {
using vm::Region;
using vm::RetiredRegions;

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
    abi::Event death;

    Capability *lookup(Handle handle, Object type = Object::none) {
        return handles.lookup(handle, type);
    }

    bool authorized(Handle handle, Rights rights);
    Handle authority();
    Handle grant(Device &device);
    [[nodiscard]] Result<Handle> claim(const abi::Resource &resource);
    i64 use_device(Handle handle, Object kind, TaskGuard &state);
    Handle grant(Port &port, u32 badge, Rights rights);
    Handle grant(Region &region, Rights rights);
    Region *export_region(Handle handle, Rights rights);
    [[nodiscard]] Status try_close_memory(Handle handle);
    Status close(Handle handle);
    Status close(Handle handle, RetiredRegions &retired);
    Status inherit(Process &from, const abi::Grant &grant, Handle &out);
    void inherit_handles(const Process &parent);
    [[nodiscard]] Result<Handle> memory(usize pages);
    [[nodiscard]] Result<u64> map(const abi::MapRequest &request);
    void cancel_waits(u64 base, u64 length);
    void stop(TaskGuard &state, i32 code, const arch::Frame *fault = nullptr, u64 address = 0);
    void reclaim(TaskGuard &state);
    void reset(TaskGuard &state, RetiredRegions &retired);
};

extern Process processes[max_processes];
extern Process *supervisor;

void bootstrap(const boot::Info &info);
Process *find_process(u64 pid);
bool take_lifecycle(abi::Event &event);
[[nodiscard]] Result<u32> launch(Process *parent, const abi::Launch &spec, TaskGuard &state);
[[nodiscard]] Result<u32> fork_process(Thread &caller, const arch::Frame &frame, TaskGuard &state);
i64 wait_process(Thread &caller, u64 pid);
} // namespace kernel
