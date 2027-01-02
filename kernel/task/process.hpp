#pragma once
#include "cap/handles.hpp"
#include "index/word_domain.hpp"
#include "thread.hpp"
#include "device/device.hpp"
#include "ipc/endpoint.hpp"
#include "lock.hpp"
#include "wait.hpp"
#include "vm/vm.hpp"
#include <xc/launch.hpp>

namespace kernel {
using vm::Region;
using vm::RetiredRegions;

enum class Life : u8 { constructing, running, stopping, zombie };

struct Lifecycle {
    Process *subject;
    index::Links<Lifecycle> links{};
};

struct Process {
    Life life{Life::constructing};
    enum class Authority : u8 { none, initial, delegated } authority_kind{};
    bool forked{};
    ProcessGate *gate{};
    u64 id;
    Subject subject{};

    bool initial() const { return authority_kind == Authority::initial; }

    DeviceState devices;
    abi::TaskLimits limits;
    u32 thread_count, live_threads, child_count;
    index::List<Thread, &Thread::member_links> members;
    vm::SharedMetadataPool<LocalReaders>::Item readers;
    TicketLock vm_lock{contention::Group::vm};
    vm::Space space;
    // A region edit requires process control or local admission
    // plus its bank lock. Readers can pin an object with the lock alone.
    // The endpoint can publish an existing reservation with a release store.
    HandleTable handles;
    u64 startup;
    u64 stack_size;
    Process *parent;
    Thread *waiter;
    index::Links<Process> sibling_links;
    index::List<Process, &Process::sibling_links> children;
    Lifecycle birth{this}, exit{this};
    u64 label;
    u32 departures; // Counted once on entry to Life::stopping.
    // The directory (then the parent, if any) and initial task exit FIFO
    // each release one reference. A private draft never enters this protocol.
    u32 references{2};
    // Directory lookup never reads the cache line of a reader count.
    WordDirectory waits;
    // The cold exit record can share the padding after the final receive hint.
    [[no_unique_address]] Endpoint endpoint;
    abi::Event death;

    Capability *lookup(Handle handle, Object type = Object::none) {
        return handles.lookup(handle, type);
    }

    bool authorized(Handle handle, Rights rights);
    [[nodiscard]] Result<Handle> root_authority();
    [[nodiscard]] Result<Handle> delegate(Process &from, Handle authority, Rights subset);
    [[nodiscard]] Result<Handle> grant(Device &device);
    [[nodiscard]] Result<Handle> claim(const abi::Resource &resource);
    Status use_device(Handle handle, Object kind, TaskGuard &state);
    [[nodiscard]] Result<Handle> grant(Port &port, u32 badge, Rights rights);
    [[nodiscard]] Result<Handle> grant(Region &region, Rights rights);
    [[nodiscard]] Result<Handle> reserve_grant(Region &region, Rights rights);
    void withdraw_grant(Handle handle, RetiredRegions &retired);
    Region *export_region(Handle handle, Rights rights);
    [[nodiscard]] Status try_close_memory(Handle handle);
    Status close(Handle handle);
    Status close(Handle handle, RetiredRegions &retired, TaskGuard &state);
    Status inherit(Process &from, const abi::Grant &grant, Handle &out);
    [[nodiscard]] Status inherit_handles(const Process &parent);
    void retire_handles(RetiredRegions &retired, LeaseReleases &leases);
    [[nodiscard]] Result<Handle> create_lease(Handle handle);
    [[nodiscard]] Result<Handle> memory(usize pages,
                                        abi::MemoryMode mode = abi::MemoryMode::shared);
    [[nodiscard]] Result<u64> map_into(vm::Space &target, const abi::MapRequest &request);

    [[nodiscard]] Result<u64> map(const abi::MapRequest &request) {
        return map_into(space, request);
    }

    void cancel_waits(u64 base, u64 length);
    void stop(TaskGuard &state, i32 code, const arch::Frame *fault = nullptr, u64 address = 0);
    void reclaim(TaskGuard &state);
    void reset(TaskGuard &state, RetiredRegions &retired);
};

inline Owner::Owner(const Process &process) : gate(process.gate) {}

void bootstrap(const boot::Info &info);
Process *find_process(Process &caller, u64 pid, TaskGuard &state);
bool take_lifecycle(abi::Event &event);
void retry_lifecycle();
[[nodiscard]] Result<u64> launch(Process &parent, Handle authority, const abi::Launch &spec,
                                 TaskGuard &state);
[[nodiscard]] Result<u64> fork_process(Thread &caller, const arch::Frame &frame, TaskGuard &state);
i64 wait_process(Thread &caller, u64 pid, TaskGuard &state);
} // namespace kernel
