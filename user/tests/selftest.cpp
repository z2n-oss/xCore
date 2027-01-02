#include "client/console.hpp"
#include "protocol/echo.hpp"
#include "protocol/fault.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>
#include <utility>

namespace {
using namespace services;

bool rights() {
    if (detail::invoke(abi::Call::start, 0) != i32(Status::denied) ||
        detail::invoke(abi::Call::claim, 0, ~u64{}) != i32(Status::denied) ||
        detail::invoke(abi::Call::shutdown) != i32(Status::denied) ||
        detail::invoke(abi::Call::interrupt_ack) != i32(Status::denied) ||
        detail::invoke(abi::Call::stats, ~u64{}) != i32(Status::fault) ||
        detail::invoke(abi::Call::stats, environment().view) != i32(Status::fault) ||
        detail::invoke(abi::Call::stats, detail::address(&environment())) != i32(Status::fault) ||
        detail::invoke(abi::Call(0xfffe)) != i32(Status::unsupported))
        return false;
    auto peer = inspect(service(Slot::terminal));
    if (!peer || peer->resource.kind != Object::port || peer->rights != Rights::send ||
        peer->resource.first || peer->resource.count || peer->badge || environment().authority ||
        service(Slot::manager) || service(Slot::io_ports) || service(Slot::irq) ||
        service(Slot::block) || service(Slot::device) || service(Slot::volume_state) ||
        detail::invoke(abi::Call::pci_enable, service(Slot::terminal).value) !=
            i32(Status::denied) ||
        inspect({}) != std::unexpected(Status::denied) ||
        inspect(Handle{0xffffffff}) != std::unexpected(Status::denied) ||
        claim({Object::interrupt, 4, 1}) != std::unexpected(Status::denied) ||
        enable_io(service(Slot::terminal)) != Status::denied ||
        acknowledge(service(Slot::terminal)) != Status::denied ||
        detail::invoke(abi::Call::make_port, 1, service(Slot::terminal).value) !=
            i32(Status::denied))
        return false;
    const auto ping = message(EchoOp::ping);
    if (request(Handle{0xffffff}, ping).status != Status::denied)
        return false;
    if (request(service(Slot::terminal), message(FaultOp::crash)).status != Status::denied)
        return false;
    if (request(service(Slot::terminal), message(TerminalOp::watch_interrupt)).status !=
        Status::denied)
        return false;
    auto old = create_memory(1);
    if (!old)
        return false;
    const auto stale = old->get();
    auto info = inspect(stale);
    if (!info || info->resource.kind != Object::region || info->resource.first ||
        info->resource.count || info->badge || info->rights != Rights::memory_all)
        return false;
    old->reset();
    auto current = create_memory(1);
    if (!current || stale == current->get() || inspect(stale) != std::unexpected(Status::denied) ||
        Mapping::map(stale) != std::unexpected(Status::denied))
        return false;
    auto m = message(EchoOp::ping);
    m.length = abi::max_text + 1;
    if (request(service(Slot::echo), m).status != Status::invalid)
        return false;
    if (request(service(Slot::echo), message(EchoOp::duplicate)).status != Status::ok)
        return false;
    auto result = request(service(Slot::echo), message(EchoOp::last_duplicate));
    return result.status == Status::ok && Status(result.message.args[0]) == Status::denied;
}

bool rings() {
    const u64 views[] = {environment().clock_address, detail::address(current_rings().completions)};
    for (auto page : views)
        if (!page || protect_range(page, page_size, Access::read_write) != Status::denied ||
            unmap_range(page, page_size) != Status::denied ||
            detail::invoke(abi::Call::stats, page) != i32(Status::fault))
            return false;
    EventLoop loop;
    Event e;
    if (loop.wait(e, 0) != Status::timeout || loop.wait(e, 10) != Status::timeout)
        return false;
    // A zero deadline submits work. Timing out the wait does not cancel
    // the accepted request or discard its completion credit.
    if (!loop.post(service(Slot::echo), 92, message(EchoOp::ping)) ||
        loop.wait(e, 0) != Status::timeout || loop.wait(e, 2000) != Status::ok || e.cookie != 92 ||
        e.status != Status::ok)
        return false;
    for (unsigned round = 0; round < 8; ++round) {
        auto ping = message(EchoOp::ping);
        for (u64 i = 0; i < abi::depth; ++i) {
            ping.args[0] = 1000 * round + i;
            if (!loop.post(service(Slot::echo), i, ping))
                return false;
        }
        if (loop.post(service(Slot::echo), 99, ping) != std::unexpected(Status::busy) ||
            loop.flush() != Status::ok)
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
    // Rejections need exactly one completion each. None of these tokens
    // has been issued to this process.
    for (u64 i = 0; i < abi::depth; ++i)
        if (loop.post_reply({~u64{}, i}) != Status::ok)
            return false;
    if (loop.post_reply({~u64{}, 42}) != Status::busy || loop.flush() != Status::ok)
        return false;
    for (u64 i = 0; i < abi::depth; ++i)
        if (!loop.try_pop(e) || e.kind != Kind::rejected_reply || e.status != Status::denied ||
            e.token() != ReplyToken{~u64{}, i})
            return false;
    if (loop.try_pop(e))
        return false;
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
           request(service(Slot::echo), message(EchoOp::ping)).status == Status::ok;
}

bool timed_call(Handle port) {
    auto memory = create_memory(1);
    if (!memory)
        return false;
    u32 finished{};
    Thread server;
    auto serve = [](void *state) -> i32 {
        auto &done = *static_cast<u32 *>(state);
        Event event;
        if (EventLoop{}.wait(event, 2000) != Status::ok || !event.token())
            return 1;
        UniqueHandle grant(event.memory);
        const auto rc = wait_word(done, 0, 2000);
        return (rc == Status::ok || rc == Status::conflict) && inspect(grant.get()) &&
                       reply(event.token()) == Status::denied
                   ? 0
                   : 1;
    };
    if (server.start(serve, &finished) != Status::ok)
        return false;
    const auto limit = Deadline::after(1000);
    Status result;
    // A self-call is admissible only after the receiver has parked.
    do {
        yield();
        result = request(port, {}, memory->get(), Rights::read, Deadline::after(20)).status;
    } while (result == Status::conflict && limit.remaining_ns());
    __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
    wake_word(finished);
    return server.join() == 0 && result == Status::timeout;
}

bool exclusive() {
    auto channel = create_channel();
    if (!channel)
        return false;
    EventLoop loop;
    const auto ping = message(EchoOp::ping);
    const auto echo = service(Slot::echo);
    const auto busy = [&] {
        auto *sq = current_rings().submissions;
        const auto tail = sq->tail;
        return loop.call(echo, ping).status == Status::busy && sq->tail == tail;
    };
    if (loop.call(channel->get(), {}).status != Status::conflict ||
        loop.call(echo, ping, {}, Rights::read, Deadline::after(0)).status != Status::timeout ||
        !timed_call(channel->get()) ||
        loop.call(echo, ping, {}, Rights::read, Deadline::after(1000)).status != Status::ok)
        return false;
    auto ticket = loop.post(channel->get(), 1, {});
    if (!ticket || !busy() || loop.flush() != Status::ok || !busy())
        return false;
    Event request;
    if (!loop.try_pop(request) || !request.token() || !busy() ||
        reply(request.token()) != Status::ok || !busy())
        return false;
    Event response;
    return loop.wait_until(response, Deadline::after(0)) == Status::ok &&
           response.ticket() == *ticket && response.status == Status::ok &&
           loop.call(echo, ping).status == Status::ok && !loop.try_pop(response);
}

bool cancellation() {
    auto port = create_channel();
    auto memory = create_memory(1);
    if (!port || !memory)
        return false;
    EventLoop loop;
    Event event;
    const auto before = statistics();
    // Every completion credit belongs to a mailbox entry. Fill the next
    // submission batch too so withdrawal cannot depend on either cursor.
    Ticket accepted[abi::depth], queued[abi::depth];
    for (auto &ticket : accepted) {
        auto posted = loop.post(port->get(), 9, {}, memory->get());
        if (!posted)
            return false;
        ticket = *posted;
    }
    if (loop.flush() != Status::ok || statistics().handles != before.handles + abi::depth)
        return false;
    for (auto &ticket : queued) {
        auto posted = loop.post(port->get(), 9, {}, memory->get());
        if (!posted || loop.cancel(*posted) != Status::ok)
            return false;
        ticket = *posted;
    }
    if (loop.flush() != Status::busy || !loop.pending_submission(queued[0]) || loop.try_pop(event))
        return false;
    for (const auto ticket : accepted)
        if (loop.cancel(ticket) != Status::ok || loop.cancel(ticket) != Status::missing)
            return false;
    const auto reap = [&](Ticket ticket) {
        return loop.try_pop(event) && event.ticket() == ticket && event.cookie == 9 &&
               event.status == Status::cancelled;
    };
    for (const auto ticket : accepted)
        if (!reap(ticket))
            return false;
    if (loop.flush() != Status::ok)
        return false;
    for (const auto ticket : queued)
        if (!reap(ticket))
            return false;
    if (loop.try_pop(event) || statistics().handles != before.handles)
        return false;

    auto delivered = loop.post(port->get(), 9, {}, memory->get());
    if (!delivered || loop.wait(event, 1000) != Status::ok || event.kind != Kind::request)
        return false;
    UniqueHandle grant{event.memory};
    const auto token = event.token();
    return loop.cancel(*delivered) == Status::ok && reap(*delivered) &&
           inspect(grant.get()).has_value() && reply(token) == Status::denied &&
           !loop.try_pop(event);
}

bool sharing() {
    auto memory = create_memory(2);
    if (!memory)
        return false;
    auto mapping = Mapping::map(memory->get(), true);
    if (!mapping)
        return false;
    auto *data = mapping->data<u64>();
    if (data[0] || data[1023])
        return false;
    *data = 0x1122334455667788ull;
    auto response =
        request(service(Slot::echo), message(EchoOp::check_memory), memory->get(), Rights::read);
    if (response.status != Status::ok || response.message.args[0] != *data ||
        Status(response.message.args[1]) != Status::denied)
        return false;
    auto write = message(EchoOp::write_memory);
    write.args[0] = 42;
    if (request(service(Slot::echo), write, memory->get(), Rights::read).status != Status::denied)
        return false;
    auto &word = *mapping->data<u32>();
    __atomic_store_n(&word, 0, __ATOMIC_RELEASE);
    EventLoop loop;
    if (!loop.post(service(Slot::echo), 77, write, memory->get(), Rights::read | Rights::write) ||
        loop.flush() != Status::ok)
        return false;
    auto status = wait_word(word, 0, 2000);
    if (status != Status::ok && status != Status::conflict)
        return false;
    Event event;
    if (loop.wait(event, 2000) != Status::ok || event.status != Status::ok || event.cookie != 77)
        return false;
    memory->reset();
    if (__atomic_load_n(&word, __ATOMIC_ACQUIRE) != 42)
        return false;
    if (wait_word(word, 42, 10) != Status::timeout)
        return false;
    if (wait_word(word, 0, 1) != Status::conflict)
        return false;
    const auto address = detail::address(&word);
    mapping->reset();
    return detail::invoke(abi::Call::wait_word, address, 0, forever) == i32(Status::fault);
}

bool retained_storage() {
    auto memory = create_storage(8193);
    if (!memory)
        return false;
    auto map = Mapping::map(memory->get(), true);
    if (!map || Mapping::map(memory->get(), true) || Mapping::map(memory->get(), false))
        return false;
    const auto base = map->address();
    const auto tail = map->size() - page_size;
    if (next_resident(base) != std::unexpected(Status::missing) ||
        populate_page(base + 1) != Status::invalid || populate_page(base + tail) != Status::ok ||
        next_resident(base) != base + tail || unmap_range(base, page_size) != Status::denied)
        return false;
    map->data()[tail] = 123;
    if (map->unmap() != Status::ok)
        return false;
    auto next = Mapping::map(memory->get(), true);
    return next && next_resident(next->address()) == next->address() + tail &&
           next->data()[tail] == 123 && discard_page(next->address() + tail) == Status::ok &&
           next_resident(next->address()) == std::unexpected(Status::missing) &&
           populate_page(next->address() + tail) == Status::ok && !next->data()[tail];
}

bool resources() {
    if (create_memory(0) != std::unexpected(Status::invalid) ||
        create_memory(~usize{}) != std::unexpected(Status::invalid))
        return false;
    // Warm the directory once. Reusing its slots must leave the number
    // of frames and referenced objects unchanged.
    Handle stale{};
    const auto churn = [&] {
        UniqueHandle objects[273];
        for (auto &object : objects) {
            auto r = create_memory(1);
            if (!r)
                return false;
            object = std::move(*r);
        }
        for (auto &object : objects) {
            const auto h = object.get();
            if (!inspect(h) ||
                inspect(Handle{h.value ^ (1ull << 40)}) != std::unexpected(Status::denied))
                return false;
        }
        if (stale && inspect(stale) != std::unexpected(Status::denied))
            return false;
        stale = objects[272].get();
        return true;
    };
    if (!churn())
        return false;
    const auto before = statistics();
    if (!churn())
        return false;
    for (unsigned i = 0; i < 64; ++i) {
        auto page = Mapping::allocate(3);
        if (!page)
            return false;
        auto *data = page->data();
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
    } checks[] = {{"authority", rights},     {"rings", rings},
                  {"exclusive", exclusive},  {"cancellation", cancellation},
                  {"sharing", sharing},      {"storage", retained_storage},
                  {"reclamation", resources}};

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
