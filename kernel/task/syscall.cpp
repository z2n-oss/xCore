#include "diag/trace.hpp"
#include "diag/print.hpp"
#include "device/device.hpp"
#include "syscall.hpp"
#include "process.hpp"
#include "thread.hpp"
#include "diag/stats.hpp"
#include "ipc/port.hpp"
#include "ipc/route.hpp"
#include "sched/scheduler.hpp"
#include "sched/words.hpp"

namespace kernel {
using namespace xc::abi;

namespace {
[[noreturn, gnu::cold]] void power_off() {
    XC_LOG(Info, debugcon, "xCore: shutdown");
    contention::dump();
    trace::dump();
    arch::shutdown();
}

i64 join(Thread &t, u64 id, u64 &value, TaskGuard &state) {
    auto *other = find_thread(t, id);
    if (!other || other == &t)
        return result(Status::invalid);
    if (other->detached || other->joiner)
        return result(Status::busy);
    if (other->phase == Phase::exited) {
        value = other->exit_value;
        other->discard(state);
        return 0;
    }
    // A joiner chain points back toward the waiting threads.
    for (auto *cursor = &t; cursor; cursor = cursor->joiner)
        if (cursor == other)
            return result(Status::conflict);
    other->joiner = &t;
    t.block(Phase::join);
    return 0;
}

// Check authority before touching an untrusted address. The current
// thread pins the process and its VM. Copying can allocate or block on
// another CPU, so take scheduler ownership only for the final decision.
template <class Spec, class F>
i64 controlled(Process &p, TaskGuard &state, u64 handle, Rights required, u64 address, F commit) {
    const Handle authority{handle};
    {
        Guard table(p.handles.lock(authority));
        if (!p.authorized(authority, required))
            return result(Status::denied);
    }
    Spec request;
    if (!p.space.fetch(address, request))
        return result(Status::fault);
    state.acquire(Owner{p});
    if (p.life != Life::running)
        return result(Status::cancelled);
    if (!p.authorized(authority, required))
        return result(Status::denied);
    return encode(commit(request));
}

// A writer can change any mask. A local pin covers only the running thread.
// A remote assignment is reconsidered by the CPU that owns its links.
void publish_affinity(Thread &caller, Thread &target) {
    const auto low = target.affinity.word(0);
    auto &published = target.queue.cq->thread.affinity;
    if (published != low)
        __atomic_store_n(&published, low, __ATOMIC_RELEASE);
    if (target.phase == Phase::scheduled && &target != &caller &&
        !target.affinity.contains(target.cpu))
        reconsider(target);
}

Status unmap(Process &p, u64 base, u64 length) {
    // Keep shared identities pinned until every reader has either
    // published its wait or discarded its old translation. Only then
    // can this writer rule out cancellation and release the last pin.
    vm::RetiredAreas removed;
    auto status = p.space.unmap(base, length, false, &removed);
    if (status == Status::ok)
        sched::cancel_mappings(p, base, length, removed.first());
    return status;
}

i64 invoke(Thread &t, arch::Frame &frame, TaskGuard &state) {
    auto &p = *t.process;
    const auto call = Call(frame.rax);
    const auto a = frame.rdi, b = frame.rsi, c = frame.rdx;

    // The executing thread pins its process and owns the VM lock. Acquire
    // process control only for handles, other tasks, delivery or blocking.
    switch (call) {
    case Call::stats: {
        auto snapshot = collect_stats();
        read_cpu_stats(snapshot);
        snapshot.free_pages = vm::free_count();
        snapshot.memory_objects = Region::count();
        return p.space.store(a, snapshot) ? 0 : result(Status::fault);
    }
    case Call::start:
        return controlled<Launch>(p, state, b, Rights::launch, a, [&](const Launch &spec) {
            return launch(p, Handle{b}, spec, state);
        });
    case Call::claim:
        return controlled<Resource>(p, state, a, Rights::hardware, b,
                                    [&](const Resource &request) { return p.claim(request); });
    case Call::close:
        return result(p.close(Handle{a}));
    case Call::storage_page: {
        const auto op = PageOp(b);
        auto rc = p.space.storage_page(a, op);
        if (rc && op == PageOp::discard)
            sched::cancel_mappings(p, a, page_size, p.space.lookup(a));
        return encode(rc);
    }
    case Call::map: {
        MapRequest request;
        if (!p.space.fetch(a, request))
            return result(Status::fault);
        return encode(p.map(request));
    }
    case Call::unmap:
        return result(unmap(p, a, b));
    case Call::protect:
    case Call::seal: {
        if (c > u32(Access::all))
            return result(Status::invalid);
        auto status = p.space.protect(a, b, Access(c), call == Call::seal);
        if (status == Status::ok && !c)
            sched::cancel_mappings(p, a, b, p.space.lookup(a));
        return result(status);
    }
    case Call::affinity_set: {
        Affinity draft;
        auto status = draft.stage(arch::cpu_count(), c, [&](unsigned index, u64 &word) {
            return p.space.fetch(b + index * sizeof(u64), word);
        });
        if (status != Status::ok)
            return result(status);
        state.acquire(Owner{p});
        if (p.life != Life::running)
            return result(Status::cancelled);
        auto *other = find_thread(t, a);
        if (!other || other->phase == Phase::exited)
            return result(Status::invalid);
        other->affinity.inherit(draft);
        publish_affinity(t, *other);
        return 0;
    }
    case Call::snapshot:
        return encode(p.space.snapshot(a, b));
    case Call::lease_key: {
        auto key = lease_key(p, {a, b}, Handle{c}, frame.r10, state);
        if (!key)
            return result(key.error());
        frame.rsi = *key;
        return 0;
    }
    case Call::reply: {
        Message message{};
        if (c && !p.space.fetch(c, message))
            return result(Status::fault);
        state.acquire(Owner{p});
        if (p.life != Life::running)
            return result(Status::cancelled);
        return result(respond(p, {a, b}, Status(frame.r10), message, state));
    }
    default:
        break;
    }
    state.acquire(Owner{p});
    if (p.life != Life::running)
        return result(Status::cancelled);
    switch (call) {
    case Call::task_limits:
        if (!a) {
            frame.rsi = p.limits.threads;
            frame.rdx = p.limits.children;
            return 0;
        }
        if (a != 1 || !b || b > ~u32{} || c > ~u32{})
            return result(Status::invalid);
        if (b > p.limits.threads || c > p.limits.children)
            return result(Status::denied);
        if (b < p.thread_count || c < p.child_count)
            return result(Status::busy);
        p.limits = {u32(b), u32(c)};
        return 0;
    case Call::exit_process:
        p.stop(state, i32(a));
        return 0;
    case Call::publish_port: {
        auto *cap = p.lookup(Handle{a}, Object::port);
        if (!cap || !has(cap->rights, Rights::bind) || cap->port->anonymous)
            return result(Status::denied);
        auto *gate = cap->port->binding();
        if (!gate)
            return result(Status::missing);
        state.acquire(Owner{p}, Owner{*gate});
        if (p.life != Life::running)
            return result(Status::cancelled);
        cap = p.lookup(Handle{a}, Object::port);
        if (!cap || !has(cap->rights, Rights::bind) || cap->port->anonymous)
            return result(Status::denied);
        auto *server = gate->object;
        if (!server || server->id != b || server->life != Life::running ||
            cap->port->binding() != gate || server->endpoint.listener != cap->port)
            return result(Status::missing);
        cap->port->publish(c != 0);
        return 0;
    }
    case Call::notify:
    case Call::stop:
        if (!p.authorized(Handle{c}, Rights::manage))
            return result(Status::denied);
        if (auto *other = find_process(p, a, state);
            other && other->life == Life::running && (call == Call::notify || !other->initial())) {
            if (p.life != Life::running)
                return result(Status::cancelled);
            if (!p.authorized(Handle{c}, Rights::manage))
                return result(Status::denied);
            if (call == Call::notify) {
                other->endpoint.notifications |= b;
                pump(*other, state);
            } else
                other->stop(state, i32(b));
            return 0;
        }
        return result(Status::missing);
    case Call::create_lease:
        return encode(p.create_lease(Handle{a}));
    case Call::leased:
        if (!p.endpoint.listener || !a)
            return result(Status::denied);
        return p.endpoint.listener->leases.watch(a, p.id);
    case Call::make_port:
        if (a == 1 && !b)
            return encode(make_port(p, PortMode::anonymous));
        if (!p.authorized(Handle{b}, Rights::allocate_port))
            return result(Status::denied);
        return encode(make_port(p, a ? PortMode::bound : PortMode::detached));
    case Call::shutdown:
        if (!p.authorized(Handle{a}, Rights::power))
            return result(Status::denied);
        power_off();
    case Call::thread_create:
        return encode(new_thread(t, a, b, c, frame.r10, {frame.r8, frame.r9}, state));
    case Call::thread_exit:
        // The VM lock serializes publication and exit across process gate
        // drops. Only the final participant returns with its mappings intact.
        if (c == thread_keep_last) {
            if (p.live_threads == 1)
                return 0;
            if (frame.r8) {
                const auto status =
                    state.unlocked(Owner{p}, [&] { return unmap(p, frame.r10, frame.r8); });
                if (status != Status::ok)
                    return result(status);
            }
        } else if (c) {
            return result(Status::invalid);
        }
        end_thread(t, a, i32(b), state);
        return 0;
    case Call::join:
        return join(t, a, frame.rsi, state);
    case Call::thread_detach: {
        auto *other = find_thread(t, a);
        if (!a || !other)
            return result(Status::invalid);
        if (other->detached || other->joiner)
            return result(Status::busy);
        if (other->phase == Phase::exited)
            other->discard(state);
        else
            other->detached = true;
        return 0;
    }
    case Call::fork_process:
        return encode(fork_process(t, frame, state));
    case Call::pci_enable:
    case Call::pci_config:
    case Call::pci_read:
    case Call::pci_write:
    case Call::pci_map_dma:
        return control_pci(p, frame);
    case Call::enable_io:
        return result(p.use_device(Handle{a}, Object::io_ports, state));
    case Call::interrupt_ack:
        return result(p.use_device(Handle{a}, Object::interrupt, state));
    default:
        return result(Status::unsupported);
    }
}
} // namespace

Status select_affinity(Thread &caller, Thread &target, u64 word, u64 mask) {
    if (!Affinity::valid(arch::cpu_count(), word, mask))
        return Status::invalid;
    target.affinity.select(unsigned(word), mask);
    publish_affinity(caller, target);
    return Status::ok;
}

// A live thread pins its ring pages and task slot until dispatch. These
// calls need no walk of the caller's memory and cannot change I/O leases.
bool handle_control(Thread &t, arch::Frame &frame, TaskGuard &state) {
    auto &p = *t.process;
    const auto a = frame.rdi, b = frame.rsi;
    const auto route = [&](auto work) {
        state.acquire(Owner{p});
        frame.rax = p.life == Life::running ? work() : result(Status::cancelled);
        return true;
    };
    switch (Call(frame.rax)) {
    case Call::current_subject:
        return route([&] { return p.subject.revision; });
    case Call::request_subject:
        frame.rax = encode(request_subject(p, {a, b}, state));
        return true;
    case Call::reserve_subject:
        return route([&] { return encode(reserve_subject(p, Handle{a})); });
    case Call::issue_subject:
        frame.rax = encode(issue_subject(p, Handle{a}, {b, frame.rdx}, Subject{frame.r10},
                                         Subject{frame.r8}, state));
        return true;
    case Call::cancel:
        frame.rax = result(cancel_request(t, Ticket{a, b}));
        return true;
    case Call::describe_handle: {
        const Handle handle{a};
        Guard table(p.handles.lock(handle));
        const auto *cap = p.lookup(handle);
        if (!cap) {
            frame.rax = result(Status::denied);
            return true;
        }
        // Capture one coherent record under the table guard. No output
        // pointer, page walk or fault is needed for these five words.
        HandleInfo info{{cap->kind, 0, 0}, cap->rights, cap->badge};
        if (is_device(cap->kind))
            info.resource = cap->device->range;
        frame.rax = u32(info.resource.kind);
        frame.rsi = info.attributes();
        frame.rdx = info.range();
        return true;
    }
    case Call::create_memory:
        // The running thread pins the allocation policy. Creating a
        // region neither walks user memory nor installs a translation.
        frame.rax = encode(p.memory(a, MemoryMode(b)));
        return true;
    case Call::close: {
        const auto rc = p.try_close_memory(Handle{a});
        if (rc == Status::busy || rc == Status::unsupported)
            return false;
        frame.rax = result(rc);
        return true;
    }
    case Call::affinity:
        return route([&]() -> i64 {
            auto *other = find_thread(t, a);
            if (!other || other->phase == Phase::exited)
                return result(Status::invalid);
            const auto cpus = arch::cpu_count();
            const auto word = frame.rdx;
            if (!b) {
                frame.rsi = word < Affinity::count(cpus) ? other->affinity.word(unsigned(word)) : 0;
                return 0;
            }
            return result(select_affinity(t, *other, word, b));
        });
    case Call::wait_process:
        return route([&] { return wait_process(t, a, state); });
    case Call::memory_size: {
        const Handle handle{a};
        Guard table(p.handles.lock(handle));
        auto *cap = p.lookup(handle, Object::region);
        frame.rax = cap ? i64(cap->region->length) : result(Status::denied);
        return true;
    }
    case Call::sleep:
        return route([&] {
            t.block(Phase::sleep, a);
            return 0;
        });
    default:
        return false;
    }
}

void handle_syscall(Thread &t, arch::Frame &frame, TaskGuard &state) {
    frame.rax = invoke(t, frame, state);
}
} // namespace kernel
