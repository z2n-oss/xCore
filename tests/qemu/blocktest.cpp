#include "client/block.hpp"
#include "client/lifecycle.hpp"

namespace {
using namespace services;

// This test can replace the filesystem service in a private archive only.
// The image builder appends 32 disposable sectors beyond the filesystem
// and then this exact final sector. Never submit a write before checking it.
constexpr usize scratch = 32;
constexpr u8 marker[block::sector_bytes] = "xCore blocktest scratch v1";
constexpr usize width = 8;
constexpr usize displacement = page_size - block::sector_bytes / 2;

bool batch(Handle port, Handle buffer, u64 start, BlockOp op, Deadline until) {
    EventLoop loop;
    Ticket tickets[width + 2]{};
    const auto count = width + 1 + (op == BlockOp::write);
    const auto info = count - 1;
    for (usize i = 0; i < count; ++i) {
        const auto ticket =
            i >= width
                ? loop.post(port, i, message(i == info ? BlockOp::info : BlockOp::flush))
                : loop.post(
                      port, i,
                      block::transfer(op, start + i, 1, displacement + i * block::sector_bytes),
                      buffer, op == BlockOp::read ? Rights::read | Rights::write : Rights::read);
        if (!ticket)
            return false;
        tickets[i] = *ticket;
    }
    for (usize i = 0; i < count; ++i) {
        Event reply{};
        if (loop.wait_until(reply, until) != Status::ok || reply.kind != Kind::response ||
            reply.status != Status::ok || reply.cookie >= count || !tickets[reply.cookie] ||
            reply.ticket() != tickets[reply.cookie] || (reply.cookie >= width && i != reply.cookie))
            return false;
        // An info reply also fences accepted I/O from a retired client.
        const auto expected =
            reply.cookie == info ? start + scratch + 1 : u64(reply.cookie < width);
        if (reply.message.args[0] != expected)
            return false;
        tickets[reply.cookie] = {};
    }
    return true;
}

bool concurrent(Handle port, u64 start, Deadline until) {
    auto region = create_memory(2);
    if (!region)
        return false;
    const auto handle = region->get();
    auto view = Mapping::map(handle, true);
    if (!view)
        return false;
    const auto read = block::transfer(BlockOp::read, start, 1);
    auto past_end = block::transfer(BlockOp::read, start, 1, view->size() - 1);
    if (request(port, read, handle, Rights::read, until).status != Status::denied ||
        request(port, past_end, handle, Rights::read | Rights::write, until).status !=
            Status::invalid)
        return false;
    auto *data = view->data() + displacement;
    constexpr usize bytes = width * block::sector_bytes;
    auto pattern = [](usize i) { return u8(i + i / block::sector_bytes + 37); };
    for (usize i = 0; i < bytes; ++i)
        data[i] = pattern(i);
    if (!batch(port, handle, start, BlockOp::write, until))
        return false;
    memset(data, 0, bytes);
    if (!batch(port, handle, start, BlockOp::read, until))
        return false;
    for (usize i = 0; i < bytes; ++i)
        if (data[i] != pattern(i))
            return false;
    return true;
}

bool exercise(Handle port, Deadline until) {
    const auto grant = inspect(port);
    if (!grant || grant->resource.kind != Object::port || grant->rights != Rights::send ||
        grant->badge != u32(Badge::block) || service(Slot::device))
        return false;
    auto disk = block::Client::open(port, until);
    if (!disk || !disk->writable() || !disk->can_flush() || disk->capacity() <= scratch + 1)
        return false;
    u8 guard[2 * sizeof(marker)];
    const auto last = disk->capacity() - 1;
    const auto start = last - scratch;
    if (disk->read(last, guard, 1, until) != Status::ok || memcmp(marker, guard, sizeof(marker)) ||
        disk->read(last, guard, 2, until) != Status::invalid ||
        disk->read(start, guard, 1, Deadline::after(0)) != Status::timeout)
        return false;

    constexpr usize bytes = scratch * block::sector_bytes;
    auto prior = Mapping::allocate(align_up(bytes) / page_size);
    auto work = Mapping::allocate(align_up(bytes) / page_size);
    if (!prior || !work || disk->read(start, prior->data(), scratch, until) != Status::ok)
        return false;
    auto *data = work->data();
    auto pattern = [](usize i) { return u8(i * 17 + i / block::sector_bytes); };
    for (usize i = 0; i < bytes; ++i)
        data[i] = pattern(i);
    if (disk->write(start, data, scratch, until) != Status::ok || disk->flush(until) != Status::ok)
        return false;
    memset(data, 0, bytes);
    if (disk->read(start, data, scratch, until) != Status::ok)
        return false;
    for (usize i = 0; i < bytes; ++i)
        if (data[i] != pattern(i))
            return false;
    return concurrent(port, start, until) &&
           disk->write(start, prior->data(), scratch, until) == Status::ok &&
           disk->flush(until) == Status::ok &&
           disk->read(start, data, scratch, until) == Status::ok &&
           !memcmp(data, prior->data(), bytes) && disk->read(last, guard, 1, until) == Status::ok &&
           !memcmp(marker, guard, sizeof(marker));
}
} // namespace

int app_main(const abi::Startup &) {
    if (!exercise(service(Slot::block), Deadline::after(5000)) || !announce_ready())
        return 1;
    EventLoop loop;
    for (;;) {
        Event event{};
        if (loop.wait(event) != Status::ok)
            return 1;
        if (stopping(event))
            return 0;
        if (event.kind != Kind::request)
            return 1;
        UniqueHandle release(event.memory);
        (void)reply(event.token(), Status::unsupported);
    }
}
