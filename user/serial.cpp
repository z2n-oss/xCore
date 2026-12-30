#include "protocol.hpp"
#include <xc/objects.hpp>

namespace {
using namespace services;
constexpr u16 base = 0x3f8;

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
    out(2, 7);
    out(4, 0xb);
    out(1, 1);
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
    configure();
    Receiver receiver;
    EventLoop loop;
    detail::invoke(abi::Call::interrupt_ack);
    for (;;) {
        Event event;
        if (loop.wait(event) != Status::ok)
            return 1;
        UniqueHandle attached(event.memory);
        if (event.kind == Kind::interrupt) {
            receiver.drain();
            detail::invoke(abi::Call::interrupt_ack);
            // Drain once more after unmasking to cover an edge during delivery.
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
