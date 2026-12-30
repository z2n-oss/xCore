#include "protocol.hpp"
#include "uart.hpp"
#include <xc/objects.hpp>

namespace {
using namespace services;

class Uart {
    u16 base_;
    u8 enabled_{};
    unsigned fifo_;

    u8 in(unsigned offset) const {
        u8 value;
        asm volatile("inb %1, %0" : "=a"(value) : "d"(u16(base_ + offset)) : "memory");
        return value;
    }

    void out(unsigned offset, u8 value) const {
        asm volatile("outb %0, %1" ::"a"(value), "d"(u16(base_ + offset)) : "memory");
    }

  public:
    explicit Uart(u16 base) : base_(base) {
        out(3, 3);
        out(1, 0);
        out(3, 0x80);
        out(0, 1);
        out(1, 0);
        out(3, 3);
        out(2, 1);
        out(4, 0xb);
        fifo_ = (in(2) & 0xc0) == 0xc0 ? 16 : 1;
    }

    Uart(const Uart &) = delete;
    Uart &operator=(const Uart &) = delete;

    ~Uart() { interrupts(false, false); }

    void interrupts(bool receive, bool transmit) {
        const auto mask = u8(receive | (unsigned(transmit) << 1));
        if (enabled_ != mask) {
            out(1, mask);
            enabled_ = mask;
        }
    }

    bool readable() const { return in(5) & 1; }

    char read() const { return char(in(0)); }

    unsigned writable() const { return in(5) & 0x20 ? fifo_ : 0; }

    void write(char c) const { out(0, c); }
};

class Console {
    Uart uart_;
    Handle irq_;
    EventLoop loop_;
    serial::Receiver input_;
    serial::Transmitter output_;

    void complete(u64 token, Status status) {
        // One interrupt may complete several earlier writes. If all SQ
        // slots are occupied, submit the prefix before trying this token.
        if (loop_.post_reply(token, status) == Status::busy) {
            (void)loop_.flush();
            if (loop_.post_reply(token, status) == Status::busy)
                (void)reply(token, status);
        }
    }

    void read() {
        input_.pump(uart_,
                    [](u64 token, const Message &data) { return reply(token, Status::ok, data); });
    }

    void request(const Event &event) {
        UniqueHandle attached(event.memory);
        const auto op = Op(event.message.op);
        if (op == Op::print) {
            const auto status = output_.submit(event.token, event.message, clock_ms());
            if (status != Status::ok)
                complete(event.token, status);
        } else if (event.badge != control) {
            complete(event.token, Status::denied);
        } else if (op == Op::input) {
            if (const auto previous = input_.replace(event.token))
                complete(previous, Status::cancelled);
            read();
        } else if (op == Op::crash) {
            __builtin_trap();
        } else {
            complete(event.token, Status::unsupported);
        }
    }

  public:
    Console(u16 base, Handle irq) : uart_(base), irq_(irq) {}

    int run() {
        if (!announce_ready() || acknowledge(irq_) != Status::ok)
            return 1;
        uart_.interrupts(true, false);
        read();
        const auto done = [this](u64 token, Status status) { complete(token, status); };
        for (;;) {
            Event event{};
            const auto status = loop_.wait(event, output_.delay(clock_ms()));
            const bool interrupt = status == Status::ok && event.kind == Kind::interrupt;
            if (status == Status::ok) {
                if (stopping(event)) {
                    output_.cancel(Status::cancelled, done);
                    if (const auto token = input_.replace(0))
                        complete(token, Status::cancelled);
                    return loop_.flush() == Status::ok ? 0 : 1;
                }
                if (interrupt) {
                    if (event.badge != irq_.value)
                        return 1;
                    // Deassert both sources before rearming this edge route.
                    uart_.interrupts(false, false);
                    read();
                } else if (event.kind == Kind::request) {
                    request(event);
                } else if (event.kind != Kind::rejected_reply || event.status != Status::denied) {
                    return 1;
                }
            } else if (status != Status::timeout) {
                return 1;
            }
            output_.pump(uart_, clock_ms(), done);
            if (interrupt && acknowledge(irq_) != Status::ok)
                return 1;
            uart_.interrupts(input_.room(), output_.pending());
            if (interrupt)
                read();
        }
    }
};
} // namespace

int app_main(const abi::Startup &) {
    const auto ports = inspect(service(io_ports));
    if (!ports || ports->resource.kind != Object::io_ports || ports->resource.count < 8 ||
        ports->rights != Rights::use || enable_io(service(io_ports)) != Status::ok)
        return 1;
    return Console(ports->resource.first, service(irq)).run();
}
