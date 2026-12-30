#include "protocol.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;

bool rights() {
    if (detail::invoke(abi::Call::start, 0) != i32(Status::denied) ||
        detail::invoke(abi::Call::shutdown) != i32(Status::denied) ||
        detail::invoke(abi::Call::interrupt_ack) != i32(Status::denied) ||
        detail::invoke(abi::Call::stats, ~u64{}) != i32(Status::fault) ||
        detail::invoke(abi::Call::stats, environment().archive) != i32(Status::fault) ||
        detail::invoke(abi::Call::stats, detail::address(&environment())) != i32(Status::fault) ||
        detail::invoke(abi::Call(0xfffe)) != i32(Status::unsupported))
        return false;
    auto peer = inspect(service(terminal));
    if (!peer || peer.value.resource.kind != Object::port || peer.value.rights != Rights::send ||
        peer.value.badge || environment().authority || service(manager) || service(io_ports) ||
        service(irq) || claim({Object::interrupt, 4, 1}).status != Status::denied ||
        enable_io(service(terminal)) != Status::denied ||
        acknowledge(service(terminal)) != Status::denied ||
        detail::invoke(abi::Call::make_port, 1, service(terminal).value) != i32(Status::denied))
        return false;
    const auto ping = message(Op::ping);
    if (request(Handle{0xffffff}, ping).status != Status::denied)
        return false;
    if (request(service(terminal), message(Op::crash)).status != Status::denied)
        return false;
    auto old = create_memory(1);
    if (!old)
        return false;
    const auto stale = old.value.get();
    old.value.reset();
    auto current = create_memory(1);
    if (!current || stale == current.value.get() || Mapping::map(stale).status != Status::denied)
        return false;
    auto m = message(Op::ping);
    m.length = abi::max_text + 1;
    if (request(service(echo), m).status != Status::invalid)
        return false;
    if (request(service(echo), message(Op::duplicate)).status != Status::ok)
        return false;
    auto result = request(service(echo), message(Op::last_duplicate));
    return result.status == Status::ok && Status(result.message.args[0]) == Status::denied;
}

bool rings() {
    EventLoop loop;
    Event e;
    if (loop.wait(e, 0) != Status::timeout || loop.wait(e, 10) != Status::timeout)
        return false;
    // A zero deadline submits work. Timing out the wait does not cancel
    // the accepted request or discard its completion credit.
    if (loop.post(service(echo), 92, message(Op::ping)) != Status::ok ||
        loop.wait(e, 0) != Status::timeout || loop.wait(e, 2000) != Status::ok || e.cookie != 92 ||
        e.status != Status::ok)
        return false;
    for (unsigned round = 0; round < 8; ++round) {
        auto ping = message(Op::ping);
        for (u64 i = 0; i < abi::depth; ++i) {
            ping.args[0] = 1000 * round + i;
            if (loop.post(service(echo), i, ping) != Status::ok)
                return false;
        }
        if (loop.post(service(echo), 99, ping) != Status::busy || loop.flush() != Status::ok)
            return false;
        u32 seen = 0;
        for (usize i = 0; i < abi::depth; ++i) {
            if (loop.wait(e, 2000) != Status::ok || e.kind != Kind::response ||
                e.status != Status::ok || e.cookie >= abi::depth ||
                e.message.args[0] != 1000 * round + e.cookie || (seen & (1u << e.cookie)))
                return false;
            seen |= 1u << e.cookie;
        }
        if (loop.try_pop(e))
            return false;
    }
    // Reject impossible producer distances without consuming anything.
    auto *sq = current_rings().submissions;
    const auto saved = sq->tail;
    __atomic_store_n(&sq->tail, saved + abi::depth + 1, __ATOMIC_RELEASE);
    const auto bad = loop.flush();
    __atomic_store_n(&sq->tail, saved, __ATOMIC_RELEASE);
    if (bad != Status::invalid)
        return false;
    const auto consumed = sq->consumed;
    __atomic_store_n(&sq->consumed, consumed + 1, __ATOMIC_RELEASE);
    const auto invalid = loop.flush();
    __atomic_store_n(&sq->consumed, consumed, __ATOMIC_RELEASE);
    return invalid == Status::invalid &&
           request(service(echo), message(Op::ping)).status == Status::ok;
}

bool sharing() {
    auto memory = create_memory(2);
    if (!memory)
        return false;
    auto mapping = Mapping::map(memory.value.get(), true);
    if (!mapping)
        return false;
    auto *data = mapping.value.data<u64>();
    if (data[0] || data[1023])
        return false;
    *data = 0x1122334455667788ull;
    auto response =
        request(service(echo), message(Op::check_memory), memory.value.get(), Rights::read);
    if (response.status != Status::ok || response.message.args[0] != *data ||
        Status(response.message.args[1]) != Status::denied)
        return false;
    auto write = message(Op::write_memory);
    write.args[0] = 42;
    if (request(service(echo), write, memory.value.get(), Rights::read).status != Status::denied)
        return false;
    auto &word = *mapping.value.data<u32>();
    __atomic_store_n(&word, 0, __ATOMIC_RELEASE);
    EventLoop loop;
    if (loop.post(service(echo), 77, write, memory.value.get(), Rights::read | Rights::write) !=
            Status::ok ||
        loop.flush() != Status::ok)
        return false;
    auto status = wait_word(word, 0, 2000);
    if (status != Status::ok && status != Status::conflict)
        return false;
    Event event;
    if (loop.wait(event, 2000) != Status::ok || event.status != Status::ok || event.cookie != 77)
        return false;
    memory.value.reset();
    if (__atomic_load_n(&word, __ATOMIC_ACQUIRE) != 42)
        return false;
    if (wait_word(word, 42, 10) != Status::timeout)
        return false;
    if (wait_word(word, 0, 1) != Status::conflict)
        return false;
    const auto address = detail::address(&word);
    mapping.value.reset();
    return detail::invoke(abi::Call::wait_word, address, 0, 10) == i32(Status::fault);
}

bool resources() {
    if (create_memory(0).status != Status::invalid ||
        create_memory(~usize{}).status != Status::invalid)
        return false;
    const auto before = statistics();
    {
        UniqueHandle objects[64];
        unsigned created = 0;
        for (auto &object : objects) {
            auto r = create_memory(1);
            if (!r) {
                if (r.status != Status::limit)
                    return false;
                break;
            }
            object.reset(r.value.release());
            ++created;
        }
        if (created < 8 || created == 64)
            return false;
    }
    for (unsigned i = 0; i < 64; ++i) {
        auto page = Mapping::allocate(3);
        if (!page)
            return false;
        auto *data = page.value.data();
        if (data[8192])
            return false;
        data[8192] = 0x5a;
    }
    const auto after = statistics();
    return before.free_pages == after.free_pages && before.memory_objects == after.memory_objects &&
           before.handles == after.handles && before.in_flight == after.in_flight;
}
} // namespace

int app_main(const abi::Startup &) {
    const struct Check {
        const char *name;
        bool (*run)();
    } checks[] = {
        {"authority", rights}, {"rings", rings}, {"sharing", sharing}, {"reclamation", resources}};

    for (auto &test : checks) {
        bool ok = test.run();
        Text<100> text;
        line(text.append(ok ? "PASS " : "FAIL ").append(test.name).c_str());
        if (!ok)
            return 1;
    }
    line("SELFTEST PASS");
    return 0;
}
