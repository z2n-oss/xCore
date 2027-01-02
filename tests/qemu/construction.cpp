// Alternate XCBP root. This executable is absent from distribution images.
#include "subjects.hpp"
#include <xc/boot/archive.hpp>
#include <xc/elf/prepare.hpp>
#include <xc/events.hpp>
#include <xc/objects.hpp>

namespace {
using namespace xc;
using namespace xc::abi;

constexpr u64 shared_address = 1ull << 40;
constexpr u64 snapshot = shared_address + page_size;
constexpr u64 initialized = snapshot + page_size;
constexpr u64 fresh = initialized + 2 * page_size;
constexpr u64 hidden = fresh + page_size;

// The alternate root owns its success marker even when kernel logging is off.
bool completed() {
    auto output = claim({Object::io_ports, 0xe9, 1});
    if (!output || enable_io(output->get()) != Status::ok)
        return false;
    for (const char *p = "construction complete\n"; *p; ++p)
        asm volatile("outb %0, $0xe9" : : "a"(*p));
    return true;
}

constexpr usize payload_size = 2 * page_size + 27;

int child() {
    const auto &start = environment();
    if (start.context_bytes != payload_size)
        return 6;
    const auto *bytes = reinterpret_cast<const u8 *>(&start + 1);
    for (usize i = 0; i < payload_size; ++i)
        if (bytes[i] != u8(i * 17 + 3))
            return 6;
    if (detail::invoke(Call::start, 0, 0) != i64(Status::denied))
        return 1;
    if (const auto authority = environment().authority) {
        // The second child can construct processes, but cannot delegate
        // its construction rights, issue device grants or power off.
        const Launch escape{.delegate = Rights::launch, .stack_size = page_size};
        const Launch unauthorized{.on_behalf = {1, 1}, .stack_size = page_size};
        if (detail::invoke(Call::start, detail::address(&unauthorized), authority.value) !=
            i64(Status::denied))
            return 4;
        if (detail::invoke(Call::start, detail::address(&escape), authority.value) !=
                i64(Status::denied) ||
            detail::invoke(Call::shutdown, authority.value) != i64(Status::denied) ||
            claim({Object::interrupt, 4, 1}) != std::unexpected(Status::denied) ||
            create_port() != std::unexpected(Status::denied) ||
            fork_process() != std::unexpected(Status::denied))
            return 4;
    }
    const auto value_at_start = *reinterpret_cast<const u64 *>(fresh);
    if (value_at_start == hidden || value_at_start == hidden + page_size) {
        // Both a resident frame and an untouched page must fault on read.
        (void)*reinterpret_cast<volatile const u8 *>(value_at_start);
        return 5;
    }
    auto &value = *reinterpret_cast<volatile u64 *>(snapshot);
    if (value != 11 || value_at_start != 23 ||
        protect_range(fresh, page_size, Access::read_write) != Status::denied ||
        protect_range(shared_address, page_size, Access::read_write) != Status::denied)
        return 2;
    u64 captured{};
    memcpy(&captured, reinterpret_cast<const void *>(initialized + page_size - 3),
           sizeof(captured));
    if (captured != 0x1122334455667788 || *reinterpret_cast<u8 *>(initialized) ||
        *reinterpret_cast<u64 *>(shared_address) != 37)
        return 3;
    value = 99;
    return 0;
}

Result<u64> submit(const Launch &request) {
    return decode_value(
        detail::invoke(Call::start, detail::address(&request), environment().authority.value));
}

Result<u64> exercise(Launch spec) {
    if (!subjects::exercise(spec, submit))
        return std::unexpected(Status::conflict);
    auto port = create_port();
    auto memory = create_memory(1);
    auto source = Mapping::allocate(2);
    if (!port || !memory || !source)
        return std::unexpected(Status::no_memory);
    auto shared = Mapping::map(memory->get(), true);
    if (!shared || spec.placements.count > 8)
        return std::unexpected(Status::invalid);
    *shared->data<u64>() = 37;
    *source->data<u64>() = 11;
    spec.listen = port->get();
    spec.grants[0] = {memory->get(), Rights::read, 0};
    Placement ranges[13];
    auto n = spec.placements.count;
    memcpy(ranges, reinterpret_cast<const void *>(spec.placements.address), n * sizeof(Placement));
    const u64 bytes = 0x1122334455667788;
    ranges[n++] = {shared_address, page_size, Access::read, Source::shared, memory->get().value};
    ranges[n++] = {snapshot, page_size, Access::read_write, Source::snapshot, source->address()};
    ranges[n++] = {initialized,   2 * page_size,           Access::read,
                   Source::bytes, detail::address(&bytes), page_size - 3,
                   sizeof(bytes)};
    ranges[n++] = {fresh, page_size, Access::read_write, Source::zero};
    ranges[n++] = {hidden, 2 * page_size, Access::none, Source::snapshot, source->address()};
    spec.placements = Input<Placement>::from(ranges, n);
    Write patch{shared_address, 0};
    spec.writes = Input<Write>::from(&patch, 1);
    const auto before = statistics();
    if (submit(spec) != std::unexpected(Status::denied) || *shared->data<u64>() != 37)
        return std::unexpected(Status::conflict);
    patch = {fresh, 23};
    const Seal seals[] = {{fresh, page_size, Access::read}, {fresh, page_size, Access::read_write}};
    spec.seals = Input<Seal>::from(seals, 2);
    if (submit(spec) != std::unexpected(Status::denied))
        return std::unexpected(Status::conflict);
    spec.seals.count = 1;
    const auto entry = spec.entry;
    spec.entry = fresh;
    if (submit(spec) != std::unexpected(Status::invalid))
        return std::unexpected(Status::conflict);
    spec.entry = entry;
    spec.context = {~u64{}, 1};
    if (submit(spec) != std::unexpected(Status::fault))
        return std::unexpected(Status::conflict);
    spec.context = {source->address(), max_context_bytes + 1};
    if (submit(spec) != std::unexpected(Status::invalid))
        return std::unexpected(Status::conflict);
    {
        // The second copy fails after the first frame has been filled.
        auto split = Mapping::allocate(2);
        if (!split ||
            protect_range(split->address() + page_size, page_size, Access::none) != Status::ok)
            return std::unexpected(Status::no_memory);
        *split->data<u8>() = 3;
        spec.context = {split->address(), page_size + 1};
        if (submit(spec) != std::unexpected(Status::fault))
            return std::unexpected(Status::conflict);
    }
    u8 payload[payload_size];
    for (usize i = 0; i < payload_size; ++i)
        payload[i] = u8(i * 17 + 3);
    spec.context = Input<u8>::from(payload, sizeof(payload));
    spec.delegate = Rights::power | Rights::hardware;
    if (submit(spec) != std::unexpected(Status::denied))
        return std::unexpected(Status::conflict);
    // A sparse reservation can consume the whole user range without
    // allocating its leaves. The clock and startup page still need a gap.
    const Placement full{page_size, (1ull << 47) - page_size, Access::read_execute, Source::zero};
    Launch crowded{.listen = spec.listen,
                   .entry = page_size,
                   .stack_size = page_size,
                   .placements = Input<Placement>::from(&full, 1)};
    if (submit(crowded) != std::unexpected(Status::no_memory))
        return std::unexpected(Status::conflict);
    auto after = statistics();
    if (before.processes != after.processes || before.threads != after.threads ||
        before.handles != after.handles || before.memory_objects != after.memory_objects)
        return std::unexpected(Status::limit);

    // All failed starts used the same endpoint. Reuse it for every successful launch.
    EventLoop loop;
    for (unsigned i = 0; i < 4; ++i) {
        if (i >= 2)
            patch.value = hidden + (i - 2) * page_size;
        spec.delegate = i == 1 ? Rights::launch | Rights::manage : Rights::none;
        spec.label = (1ull << 50) + i;
        const auto pid = submit(spec);
        if (!pid)
            return pid;
        Event event{};
        if (loop.wait(event, 2000) != Status::ok || event.source != *pid ||
            event.kind != Kind::started || event.message.args[0] != spec.label ||
            loop.wait(event, 2000) != Status::ok || event.source != *pid ||
            event.kind != Kind::exited)
            return std::unexpected(Status::conflict);
        if (i >= 2) {
            if (event.status != Status::fault || event.message.op != 14 ||
                event.message.args[2] != patch.value)
                return std::unexpected(Status::fault);
        } else if (event.status != Status::ok || event.message.args[0] ||
                   *source->data<u64>() != 11)
            return std::unexpected(Status::fault);
    }
    return 0;
}
} // namespace

int app_main(const xc::abi::Startup &) {
    const auto &env = xc::environment();
    if (!env.view)
        return env.context_bytes == sizeof(subjects::Probe) ? subjects::child(env) : child();
    const auto archive = xc::boot::Archive::view(env.view, env.view_bytes);
    const auto file = archive.find("construction");
    auto missing = [](const char *) -> xc::Result<xc::Bytes> {
        return std::unexpected(xc::Status::missing);
    };
    xc::elf::ProgramRecord record;
    if (file >= 0 && xc::elf::prepare({}, record, archive.file(file), {}, missing, exercise) &&
        completed())
        xc::detail::invoke(xc::abi::Call::shutdown, env.authority.value);
    return 1;
}
