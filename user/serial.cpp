#include "protocol.hpp"
#include <xc/objects.hpp>

namespace {
using namespace services;
u16 base;

u8 in(unsigned offset) {
    u8 value;
    asm volatile("inb %1, %0" : "=a"(value) : "d"(u16(base + offset)) : "memory");
    return value;
}

void out(unsigned offset, u8 value) {
    asm volatile("outb %0, %1" ::"a"(value), "d"(u16(base + offset)) : "memory");
}

void put(char c) {
    while (!(in(5) & 0x20))
        asm volatile("pause");
    out(0, c);
}

void configure() {
    out(3, 3);
    out(1, 0);
    out(3, 0x80);
    out(0, 1);
    out(1, 0);
    out(3, 3);
    out(2, 1);
    out(4, 0xb);
}

class Receiver {
    char data_[1024];
    u32 head_{}, tail_{};
    u64 pending_{};

  public:
    void drain() {
        while (in(5) & 1) {
            char c = char(in(0));
            if (tail_ - head_ < sizeof(data_))
                data_[tail_++ % sizeof(data_)] = c;
        }
        if (!pending_ || head_ == tail_)
            return;
        Message m{};
        m.length = min(tail_ - head_, abi::max_text);
        for (usize i = 0; i < m.length; ++i)
            m.text[i] = data_[(head_ + i) % sizeof(data_)];
        if (reply(pending_, Status::ok, m) == Status::ok)
            head_ += m.length;
        pending_ = 0;
    }

    void read(u64 token) {
        if (pending_)
            reply(pending_, Status::cancelled);
        pending_ = token;
        drain();
    }
};
} // namespace

int app_main(const abi::Startup &) {
    const auto ports = inspect(service(io_ports));
    const auto input = service(irq);
    if (!ports || ports.value.resource.kind != Object::io_ports || ports.value.resource.count < 8 ||
        ports.value.rights != Rights::use || enable_io(service(io_ports)) != Status::ok)
        return 1;
    base = ports.value.resource.first;
    configure();
    Receiver receiver;
    EventLoop loop;
    if (!announce_ready() || acknowledge(input) != Status::ok)
        return 1;
    out(1, 1);
    receiver.drain();
    for (;;) {
        Event event;
        if (loop.wait(event) != Status::ok)
            return 1;
        if (stopping(event)) {
            out(1, 0);
            return 0;
        }
        UniqueHandle attached(event.memory);
        if (event.kind == Kind::interrupt) {
            if (event.badge != input.value)
                return 1;
            // Hold the source deasserted while rearming the edge-triggered
            // route. Data arriving in that window causes a fresh edge when
            // receive interrupts are enabled again.
            out(1, 0);
            receiver.drain();
            if (acknowledge(input) != Status::ok)
                return 1;
            out(1, 1);
            receiver.drain();
            continue;
        }
        auto op = Op(event.message.op);
        if (op == Op::print) {
            for (u32 i = 0; i < event.message.length; ++i) {
                char c = event.message.text[i];
                if (c == '\n')
                    put('\r');
                put(c);
            }
            reply(event.token);
        } else if (event.badge != control) {
            reply(event.token, Status::denied);
        } else if (op == Op::input) {
            receiver.read(event.token);
        } else if (op == Op::crash) {
            __builtin_trap();
        } else {
            reply(event.token, Status::unsupported);
        }
    }
}
