#include "device/device.hpp"
#include "arch/x86_64/pci/bus.hpp"
#include "fixture_process.hpp"
#include "ipc/port.hpp"
#include "vm/metadata.hpp"
#include <atomic>
#include <barrier>
#include <latch>
#include <thread>

namespace kernel {
using namespace xc::abi;
extern thread_local unsigned host_cpu;
extern thread_local std::latch *on_wait;

namespace arch::pci {
struct Function {
    bool enabled{}, armed{};
    vm::Region *pinned{};
};

Function ports[device_vectors - irq_count + 1];

Result<Function *> select(u32 identity) {
    if (identity >= device_vectors - irq_count + 1)
        return std::unexpected(Status::missing);
    return ports + identity;
}

Status enable(Function &fn, unsigned, u64 &) {
    if (fn.enabled)
        panic("duplicate device enable");
    fn.enabled = true;
    return Status::ok;
}

void reset(Function &fn, unsigned) {
    if (!fn.enabled || fn.armed)
        panic("withdrawal before mask");
    fn.enabled = false;
    if (fn.pinned)
        fn.pinned->drop();
    fn.pinned = nullptr;
}

void route(Function &fn, bool enabled) {
    fn.armed = enabled;
}

Result<u64> map(Function &fn, unsigned, vm::Region &memory) {
    if (fn.pinned)
        return std::unexpected(Status::busy);
    memory.retain();
    fn.pinned = &memory;
    return u64{1} << 32;
}

Result<u32> config(Function &, u64, u64) {
    return 0xfeedbabe;
}

Result<u64> access(Function &, u64, u64, u64, bool, u64) {
    return ~u64{};
}
} // namespace arch::pci

namespace {
u32 routed;
thread_local unsigned acknowledgements;

void check(bool value, const char *why) {
    if (!value)
        panic(why);
}

void signal(unsigned line) {
    const auto before = acknowledgements;
    check(interrupt(line) && acknowledgements == before + 1, "uncontended IRQ delivery");
}

Handle issued(Result<Handle> handle) {
    check(handle.has_value(), "device fixture allocation failed");
    return *handle;
}

void drop(Process &owner, Handle handle, TaskGuard &state) {
    RetiredRegions retired;
    check(state.contains(Owner{owner}) && owner.close(handle, retired, state) == Status::ok &&
              !retired && !owner.lookup(handle),
          "device close did not retire its handle");
}

void growth(const std::atomic<unsigned> &pages) {
    constexpr unsigned stride = vm::SharedMetadataPool<Device>::capacity;
    constexpr unsigned total = stride * 3 + 1;
    static_assert(total > 64 && total * 2 <= 65536);
    FixtureProcess owner{};
    owner.life = Life::running;
    TaskGuard state(Owner{owner});
    check(owner.handles.prepare() == Status::ok, "device owner startup");
    Handle handles[total];
    Device *anchors[4];
    for (unsigned i = 0; i < total; ++i) {
        handles[i] = issued(owner.claim({Object::io_ports, i * 2, 1}));
        if (!(i % stride))
            anchors[i / stride] = owner.lookup(handles[i])->device;
    }
    check(owner.devices.handles == total, "incorrect device count after growth");
    // Port 63 is free, port 64 is occupied. A failing overlap across
    // words must leave every prefix bit free.
    check(owner.claim({Object::io_ports, 63, 2}) == std::unexpected(Status::conflict),
          "overlapping I/O range accepted");
    drop(owner, issued(owner.claim({Object::io_ports, 63, 1})), state);

    const auto peak = pages.load();
    for (unsigned i = 0; i < total; ++i)
        if (i % stride)
            drop(owner, handles[i], state);
    check(pages.load() == peak && owner.devices.handles == 4, "released a pinned slab");
    unsigned left = 4;
    for (unsigned n : {1u, 3u, 0u, 2u}) {
        const auto index = n * stride;
        auto *device = owner.lookup(handles[index])->device;
        check(device == anchors[n] && device->refs == 1 && device->range.first == index * 2,
              "moved or corrupted a live device");
        drop(owner, handles[index], state);
        --left;
        check(pages.load() == peak - (4 - left) && owner.devices.handles == left,
              "sparse device reclamation");
    }
    check(owner.devices.idle(), "stale device state");
}

void rollback(unsigned &budget, const std::atomic<unsigned> &pages) {
    constexpr Resource ports{Object::io_ports, 65406, 130};
    constexpr Resource line{Object::interrupt, 4, 1};
    {
        FixtureProcess owner{};
        owner.life = Life::running;
        TaskGuard state(Owner{owner});
        check(owner.handles.prepare({.slots = 1}) == Status::ok, "limited owner startup");
        const auto before = pages.load();
        owner.authority_kind = Process::Authority::initial;
        const auto blocker = issued(owner.root_authority());
        for (auto range : {ports, line}) {
            check(owner.claim(range) == std::unexpected(Status::limit) && owner.devices.idle() &&
                      pages.load() == before,
                  "handle policy refusal leaked a device");
        }
        drop(owner, blocker, state);
        for (auto range : {ports, line}) {
            budget = 0;
            check(owner.claim(range) == std::unexpected(Status::no_memory) &&
                      owner.devices.idle() && pages.load() == before,
                  "device frame failure");
            budget = ~0u;
            drop(owner, issued(owner.claim(range)), state);
        }
        check(owner.claim({Object::io_ports, ports.first, ports.count + 1}) ==
                      std::unexpected(Status::invalid) &&
                  owner.claim({Object::io_ports, 0, 0}) == std::unexpected(Status::invalid) &&
                  owner.claim({Object::interrupt, arch::irq_count, 1}) ==
                      std::unexpected(Status::invalid),
              "invalid resource range");
    }
    FixtureProcess owner{};
    owner.life = Life::running;
    TaskGuard state(Owner{owner});
    check(owner.handles.prepare() == Status::ok, "table owner startup");
    Handle blockers[HandleTable::per_segment];
    owner.authority_kind = Process::Authority::initial;
    for (auto &handle : blockers)
        handle = issued(owner.root_authority());
    const auto before = pages.load();
    // The first page is a device slab. Fail each subsequent metadata
    // acquisition needed to install the grant in a new segment.
    for (auto available : {1u, 2u}) {
        budget = available;
        check(owner.claim(line) == std::unexpected(Status::no_memory) && !budget &&
                  owner.devices.idle() && pages.load() == before,
              "device survived failed handle growth");
        state.reset();
        signal(line.first);
        check(!routed && owner.devices.idle(), "failed grant published an IRQ owner");
        state.acquire(Owner{owner});
    }
    budget = ~0u;
    drop(owner, issued(owner.claim(line)), state);
    for (auto handle : blockers)
        drop(owner, handle, state);
}

void delegation() {
    FixtureProcess root{}, manager{}, driver{};
    root.life = manager.life = driver.life = Life::running;
    root.authority_kind = Process::Authority::initial;
    manager.authority_kind = Process::Authority::delegated;
    TaskGuard state;
    state.acquire(Owner{root}, Owner{manager});
    const auto raw = issued(root.claim({Object::interrupt, 4, 1}));
    Handle capability, lease;
    check(manager.inherit(root, {raw, Rights::transfer, 0}, capability) == Status::ok &&
              manager.use_device(capability, Object::interrupt, state) == Status::denied,
          "construction grant enabled device use");
    state.acquire(Owner{manager}, Owner{driver});
    check(driver.inherit(manager, {capability, Rights::transfer, 0}, lease) == Status::denied &&
              driver.inherit(manager, {capability, Rights::use, 0}, lease) == Status::ok,
          "transitive construction grant");
    drop(manager, capability, state);
    check(driver.use_device(lease, Object::interrupt, state) == Status::ok && routed == (1u << 4),
          "manager exit revoked a live driver lease");
    driver.life = Life::stopping;
    RetiredRegions retired;
    LeaseReleases leases;
    driver.retire_handles(retired, leases);
    check(!driver.lookup(lease) && driver.devices.idle() && !routed, "retired device lease");
    state.acquire(Owner{root});
    drop(root, raw, state);
}

void assignment() {
    FixtureProcess root{}, owner{};
    root.life = owner.life = Life::running;
    root.authority_kind = Process::Authority::initial;
    TaskGuard state;
    state.acquire(Owner{root}, Owner{owner});
    check(root.handles.prepare() == Status::ok && owner.handles.prepare() == Status::ok,
          "PCI handle setup");
    check(root.claim({Object::io_ports, 0xcf7, 2}) == std::unexpected(Status::denied) &&
              root.claim({Object::pci, 0, 2}) == std::unexpected(Status::invalid) &&
              root.claim({Object::pci, ~0u, 1}) == std::unexpected(Status::missing),
          "PCI selection validation");
    constexpr unsigned total = arch::device_vectors - arch::irq_count;
    Handle raw[total];
    for (unsigned i = 0; i < total; ++i)
        raw[i] = issued(root.claim({Object::pci, i, 1}));
    check(root.claim({Object::pci, total, 1}) == std::unexpected(Status::limit) &&
              root.claim({Object::pci, 0, 1}) == std::unexpected(Status::conflict),
          "PCI vector reservation");
    Handle handle;
    const auto source = raw[total - 1];
    check(owner.inherit(root, {source, Rights::use, 0}, handle) == Status::ok &&
              owner.use_device(handle, Object::interrupt, state) == Status::denied,
          "IRQ armed before activation");
    arch::Frame frame{};
    const auto call = [&](Call op, Handle memory = {}) {
        frame.rax = u64(op);
        frame.rdi = handle.value;
        frame.rsi = memory.value;
        return control_pci(owner, frame);
    };
    constexpr auto line = arch::device_vectors - 1;
    check(call(Call::pci_config) == i32(Status::denied) && call(Call::pci_enable) == line &&
              call(Call::pci_enable) == line && call(Call::pci_config) == 0xfeedbabe &&
              call(Call::pci_read) == 0 && frame.rsi == ~u64{},
          "PCI owner or register width");
    frame.rax = u64(Call::pci_enable);
    frame.rdi = source.value;
    check(control_pci(root, frame) == i32(Status::busy) && !frame.rsi, "multiple PCI owners");
    auto memory = vm::Region::create(page_size);
    check(bool(memory), "test DMA region");
    const auto read_only = issued(owner.grant(*memory, Rights::read));
    const auto writable = issued(owner.grant(*memory, Rights::read | Rights::write));
    auto &fn = arch::pci::ports[total - 1];
    check(call(Call::pci_map_dma, read_only) == i32(Status::denied) &&
              call(Call::pci_map_dma, writable) == (1ll << 32) &&
              call(Call::pci_map_dma, writable) == i32(Status::busy),
          "unverified DMA authority");
    drop(owner, writable, state);
    drop(owner, read_only, state);
    check(fn.pinned == memory.get() && memory->refs == 2 &&
              owner.use_device(handle, Object::interrupt, state) == Status::ok && fn.armed,
          "DMA reference or MSI-X enable");
    state.reset();
    signal(line);
    state.acquire(Owner{root}, Owner{owner});
    Event event{};
    check(!fn.armed && take_interrupt(owner, event) && event.message.args[0] == line &&
              event.correlation == handle.value,
          "high MSI-X vector lost");
    drop(owner, handle, state);
    check(!fn.enabled && !fn.pinned && memory->refs == 1 &&
              call(Call::pci_enable) == i32(Status::denied),
          "reset, pin release or stale handle");
    frame.rax = u64(Call::pci_enable);
    frame.rdi = source.value;
    check(control_pci(root, frame) == line, "PCI replacement");
    for (auto item : raw)
        drop(root, item, state);
}

void leases() {
    FixtureProcess owner{}, peer{};
    owner.life = peer.life = Life::running;
    TaskGuard state;
    state.acquire(Owner{owner}, Owner{peer});
    check(owner.handles.prepare() == Status::ok && peer.handles.prepare() == Status::ok,
          "lease owner startup");
    constexpr Resource line{Object::interrupt, 0, 1}, alias{Object::interrupt, 2, 1};
    const auto source = issued(owner.claim(line));
    Handle lease;
    check(peer.inherit(owner, {source, Rights::use, 0}, lease) == Status::ok &&
              peer.use_device(lease, Object::interrupt, state) == Status::ok && routed == 1 &&
              owner.use_device(source, Object::interrupt, state) == Status::busy,
          "exclusive device lease");
    drop(owner, source, state);
    check(owner.claim(alias) == std::unexpected(Status::conflict),
          "duplicate reservation through a pin alias");
    // Pins 95 and 31 are distinct even though they share their low five bits.
    drop(owner, issued(owner.claim({Object::interrupt, 1, 1})), state);

    state.reset();
    signal(line.first);
    state.acquire(Owner{peer});
    Event event{};
    check(!routed && take_interrupt(peer, event) && event.kind == Kind::interrupt &&
              event.correlation == lease.value && event.message.args[0] == line.first,
          "IRQ payload lost its lease");
    check(peer.use_device(lease, Object::interrupt, state) == Status::ok && routed == 1,
          "IRQ rearm");
    const auto before = acknowledgements;
    check(!interrupt(line.first) && acknowledgements == before + 1 && !routed &&
              !take_interrupt(peer, event),
          "IRQ waited behind a busy owner");
    check(peer.use_device(lease, Object::interrupt, state) == Status::ok && !routed,
          "rearmed a masked pending IRQ");
    state.reset();
    retry_interrupt(line.first);
    retry_interrupt(line.first);
    state.acquire(Owner{peer});
    check(!routed && take_interrupt(peer, event) && event.correlation == lease.value &&
              !take_interrupt(peer, event),
          "deferred IRQ was lost or duplicated");
    check(peer.use_device(lease, Object::interrupt, state) == Status::ok && routed == 1,
          "deferred IRQ rearm");
    state.reset();
    signal(line.first);
    state.acquire(Owner{peer});
    drop(peer, lease, state);
    state.reset();
    signal(line.first);
    check(!take_interrupt(peer, event) && peer.devices.idle() && !routed,
          "IRQ survived the last handle");
    state.acquire(Owner{owner});
    drop(owner, issued(owner.claim(alias)), state);
}

// Pause after the controller snapshot, then replace the lease while the
// old CPU is waiting for the process. Both handles can have the same value.
void delayed_irq() {
    FixtureProcess old{}, next{};
    old.life = next.life = Life::running;
    old.id = TaskId{}.next(0);
    next.id = TaskId{}.next(1);
    constexpr Resource line{Object::interrupt, 4, 1};
    TaskGuard owners;
    owners.acquire(Owner{old}, Owner{next});
    auto source = issued(old.claim(line));
    Handle replacement;
    check(next.inherit(old, {source, Rights::use, 0}, replacement) == Status::ok &&
              old.use_device(source, line.kind, owners) == Status::ok,
          "delayed IRQ setup");
    std::latch sampled(1);
    std::jthread pending([&] {
        host_cpu = 1;
        on_wait = &sampled;
        check(!interrupt(line.first) && acknowledgements == 1 && !routed,
              "busy IRQ acknowledgement");
        retry_interrupt(line.first);
        check(!on_wait, "retry skipped the owner gate");
    });
    sampled.wait();
    drop(old, source, owners);
    check(next.use_device(replacement, line.kind, owners) == Status::ok, "IRQ lease handoff");
    owners.reset();
    pending.join();
    check(routed == (1u << line.first) && old.devices.idle() && !next.devices.interrupts,
          "stale IRQ masked or notified the replacement");
    signal(line.first);
    owners.acquire(Owner{next});
    Event event{};
    check(take_interrupt(next, event) && event.correlation == replacement.value && !routed,
          "replacement missed its IRQ");
    drop(next, replacement, owners);
}

void contenders() {
    FixtureProcess peers[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        peers[i].id = TaskId{}.next(i);
        peers[i].life = Life::running;
        check(peers[i].handles.prepare() == Status::ok, "contender startup");
    }
    constexpr Resource io{Object::io_ports, 0x300, 4}, irq{Object::interrupt, 4, 1};
    for (auto range : {io, irq}) {
        Handle shared[2]{issued(peers[0].claim(range))};
        check(peers[1].inherit(peers[0], {shared[0], Rights::use, 0}, shared[1]) == Status::ok,
              "contender inheritance");
        Port listener;
        listener.retain(); // Represents the creator's handle.
        bool bound[2]{};
        Status status[2]{};
        Result<Handle> overlap[2];
        std::barrier start(2);
        auto compete = [&](unsigned i) {
            host_cpu = i + 1;
            // Each worker has exclusive ownership of its fixture. Only
            // the resource, lease and port are shared between workers.
            TaskGuard state(Owner{peers[i]});
            start.arrive_and_wait();
            overlap[i] = peers[i].claim({Object::io_ports, 63 + i, 2});
            start.arrive_and_wait();
            bound[i] = listener.bind(peers[i]);
            start.arrive_and_wait();
            status[i] = peers[i].use_device(shared[i], range.kind, state);
        };
        {
            std::jthread first(compete, 0), second(compete, 1);
        }
        const unsigned holder = overlap[0] ? 0 : 1;
        check(overlap[1 - holder] == std::unexpected(Status::conflict) &&
                  peers[holder].close(issued(overlap[holder])) == Status::ok,
              "concurrent overlapping claims");
        auto &server = peers[bound[0] ? 0 : 1];
        check(bound[0] != bound[1] && listener.binding() == server.gate && !listener.destination(),
              "concurrent port binding");
        {
            TaskGuard state(Owner{server});
            listener.unbind(server);
            check(listener.release(), "binding leaked its reference");
        }
        const unsigned old = status[0] == Status::ok ? 0 : 1;
        const unsigned next = 1 - old;
        check(status[old] == Status::ok && status[next] == Status::busy, "contended device lease");
        if (range.kind == Object::interrupt) {
            signal(irq.first);
            check(peers[old].devices.interrupts, "missing IRQ before lease change");
        }
        check(peers[old].close(shared[old]) == Status::ok && peers[old].devices.idle(),
              "old device lease survived close");
        {
            TaskGuard state(Owner{peers[next]});
            check(peers[next].use_device(shared[next], range.kind, state) == Status::ok &&
                      !peers[next].devices.interrupts,
                  "device takeover");
        }
        check(peers[next].close(shared[next]) == Status::ok && peers[next].devices.idle() &&
                  !routed,
              "device final release");
    }
}
} // namespace

u32 arch::irq_pin(unsigned line) {
    if (!line || line == 2)
        return 95;
    if (line == 1)
        return 31;
    return line == 4 ? 119 : line;
}

void arch::end_interrupt() {
    ++acknowledgements;
}

void arch::route_interrupt(unsigned line, bool enable) {
    check(line < irq_count, "invalid routed line");
    if (enable)
        routed |= 1u << line;
    else
        routed &= ~(1u << line);
}

void check_devices(unsigned &budget, const std::atomic<unsigned> &pages) {
    const auto before = pages.load();
    const auto handles = count_handles();
    growth(pages);
    rollback(budget, pages);
    delegation();
    leases();
    assignment();
    delayed_irq();
    contenders();
    check(pages.load() == before && count_handles() == handles, "device test leaked ownership");
}
} // namespace kernel
