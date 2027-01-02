#include "client/lifecycle.hpp"
#include "protocol/terminal.hpp"
#include "protocol/fault.hpp"
#include "uart.hpp"
#include "services/service_loop.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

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
    ServiceLoop<> loop_;
    Mapping hidden_page_;
    abi::ReplyToken prompt_{};
    serial::Receiver input_;
    serial::Transmitter output_;

    // Fault injection is restricted to the same control badge as crash.
    // Prove that an active peer can use the lease before closing it. A
    // successful second read fails the test with UD2. Revocation requires #GP.
    [[noreturn]] void revoke_io(abi::ReplyToken token) {
        const auto owner = cpu();
        const auto cpus = cpu_count();
        if (cpus < 2 || pin_cpu(owner) != Status::ok)
            __builtin_trap();
        uart_.interrupts(false, false);

        struct Check {
            Uart &uart;
            u32 peer;
            u64 deadline;
            u32 phase{};
        } check{uart_, (owner + 1) % cpus, clock_ms() + 3000};

        auto probe = [](void *arg) -> i32 {
            auto &test = *static_cast<Check *>(arg);
            if (cpu() != test.peer)
                __builtin_trap();
            (void)test.uart.writable();
            __atomic_store_n(&test.phase, 1, __ATOMIC_RELEASE);
            // Keep the old address space resident, with no system calls.
            while (__atomic_load_n(&test.phase, __ATOMIC_ACQUIRE) == 1) {
                if (clock_ms() >= test.deadline)
                    __builtin_trap();
                asm volatile("pause" ::: "memory");
            }
            (void)test.uart.writable();
            __builtin_trap();
        };
        Thread peer;
        if (peer.start_on(probe, &check, check.peer) != Status::ok)
            __builtin_trap();
        while (!__atomic_load_n(&check.phase, __ATOMIC_ACQUIRE)) {
            if (clock_ms() >= check.deadline)
                __builtin_trap();
            asm volatile("pause" ::: "memory");
        }
        if (reply(token) != Status::ok)
            __builtin_trap();
        UniqueHandle lease{service(Slot::io_ports)};
        lease.reset();
        if (enable_io(service(Slot::io_ports)) != Status::denied)
            __builtin_trap();
        __atomic_store_n(&check.phase, 2, __ATOMIC_RELEASE);
        (void)peer.join();
        __builtin_trap();
    }

    void request(const Event &event) {
        UniqueHandle attached(event.memory);
        const auto op = TerminalOp(event.message.op);
        if (op == TerminalOp::print) {
            const auto status = output_.submit(event.token(), event.message, clock_ms());
            if (status != Status::ok)
                loop_.respond(event.token(), status);
        } else if (event.badge != u32(Badge::control)) {
            loop_.respond(event.token(), Status::denied);
        } else if (op == TerminalOp::hidden_line) {
            const auto offset = event.message.args[0];
            if ((!attached && offset) || !event.message.length || prompt_ ||
                offset % alignof(HiddenLine) || offset > page_size - sizeof(HiddenLine)) {
                loop_.respond(event.token(), Status::invalid);
                return;
            }
            Mapping page;
            if (attached) {
                auto view = Mapping::create({.length = page_size, .memory = attached.get()});
                if (!view) {
                    loop_.respond(event.token(), view.error());
                    return;
                }
                page = std::move(*view);
            }
            // Queue only after obtaining the mapping. No byte of the
            // prompt reaches the UART until the hidden reader is installed.
            const auto status = output_.submit(event.token(), event.message, clock_ms());
            if (status != Status::ok) {
                loop_.respond(event.token(), status);
                return;
            }
            prompt_ = event.token();
            auto *line = page ? reinterpret_cast<HiddenLine *>(page.data() + offset) : nullptr;
            if (auto old = input_.read_hidden(event.token(), line))
                loop_.respond(old, Status::cancelled);
            hidden_page_ = std::move(page);
            input_.pump(uart_, reply);
        } else if (op == TerminalOp::input || op == TerminalOp::watch_interrupt) {
            using Mode = serial::Receiver::Mode;
            const auto mode = op == TerminalOp::input ? Mode::input : Mode::interrupt;
            if (const auto previous = input_.replace(event.token(), mode))
                loop_.respond(previous, Status::cancelled);
            input_.pump(uart_, reply);
        } else if (FaultOp(event.message.op) == FaultOp::revoke_io) {
            revoke_io(event.token());
        } else if (FaultOp(event.message.op) == FaultOp::crash) {
            __builtin_trap();
        } else {
            loop_.respond(event.token(), Status::unsupported);
        }
    }

  public:
    Console(u16 base, Handle irq) : uart_(base), irq_(irq) {}

    int run() {
        if (!announce_ready() || acknowledge(irq_) != Status::ok)
            return 1;
        input_.rearm(uart_, false, reply);
        const auto done = [this](abi::ReplyToken token, Status status) {
            if (token == prompt_) {
                prompt_ = {};
                // A prompt is a prefix of the read. Only the reader
                // completes the call, including for queued typeahead.
                if (status == Status::ok || !input_.hidden())
                    return;
                input_.replace({});
            }
            loop_.respond(token, status);
        };
        for (;;) {
            Event event{};
            const auto status = loop_.wait(event, output_.delay(clock_ms()));
            const bool interrupt = status == Status::ok && event.kind == Kind::interrupt;
            if (status == Status::ok) {
                if (stopping(event)) {
                    output_.cancel(Status::cancelled, done);
                    if (const auto token = input_.replace({}))
                        loop_.respond(token, Status::cancelled);
                    return loop_.flush() == Status::ok ? 0 : 1;
                }
                if (interrupt) {
                    if (event.correlation != irq_.value)
                        return 1;
                    // Deassert both sources before rearming this edge route.
                    uart_.interrupts(false, false);
                    input_.pump(uart_, reply);
                } else if (event.kind == Kind::request) {
                    request(event);
                } else {
                    return 1;
                }
            } else if (status != Status::timeout) {
                return 1;
            }
            output_.pump(uart_, clock_ms(), done);
            if (interrupt) {
                if (acknowledge(irq_) != Status::ok)
                    return 1;
                input_.rearm(uart_, output_.pending(), reply);
            } else
                uart_.interrupts(input_.receiving(), output_.pending());
            if (hidden_page_ && !input_.hidden())
                hidden_page_.reset();
        }
    }
};
} // namespace

int app_main(const abi::Startup &) {
    const auto ports = inspect(service(Slot::io_ports));
    if (!ports || ports->resource.kind != Object::io_ports || ports->resource.count < 8 ||
        ports->rights != Rights::use || enable_io(service(Slot::io_ports)) != Status::ok)
        return 1;
    return Console(ports->resource.first, service(Slot::irq)).run();
}
