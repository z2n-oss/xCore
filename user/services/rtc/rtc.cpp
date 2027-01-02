#include "device.hpp"
#include "client/lifecycle.hpp"
#include "protocol/civil_time.hpp"
#include "protocol/fault.hpp"
#include "services/service_loop.hpp"
#include <xc/objects.hpp>

namespace {
using namespace services;

struct Cmos {
    u16 index;

    u8 operator()(u8 reg) const {
        u8 value;
        asm volatile("outb %0, %1" ::"a"(reg), "d"(index) : "memory");
        asm volatile("inb %1, %0" : "=a"(value) : "d"(u16(index + 1)) : "memory");
        return value;
    }
};

Status synchronize(civil::Clock &clock, Cmos device) {
    auto utc = rtc::sample(device);
    if (utc == std::unexpected(Status::busy)) {
        // Yield through the sub-millisecond register update. An unhealthy
        // device must never hold service startup or an operator indefinitely.
        sleep_ms(1);
        utc = rtc::sample(device);
    }
    return utc ? clock.publish(*utc, clock_ns()) : utc.error();
}

Status adjust(civil::Clock &clock, Cmos device, const Event &event) {
    if (event.badge != u32(Badge::control))
        return Status::denied;
    const auto &call = event.message;
    if (FaultOp(call.op) == FaultOp::crash)
        __builtin_trap();
    switch (civil::Op(call.op)) {
    case civil::Op::synchronize:
        return synchronize(clock, device);
    case civil::Op::set:
        return clock.publish(call.args[0], clock_ns());
    }
    return Status::unsupported;
}
} // namespace

int app_main(const abi::Startup &) {
    const auto handle = service(Slot::io_ports);
    const auto ports = inspect(handle);
    if (!ports || ports->resource.kind != Object::io_ports || ports->resource.count != 2 ||
        ports->rights != Rights::use || enable_io(handle) != Status::ok)
        return 1;
    const Cmos device{u16(ports->resource.first)};
    auto memory = Mapping::map(service(Slot::civil_clock), true);
    if (!memory || memory->size() != page_size)
        return 1;
    auto &clock = *memory->data<civil::Clock>();
    if (!clock.ready())
        (void)synchronize(clock, device);
    if (!announce_ready())
        return 1;
    ServiceLoop loop;
    for (;;) {
        Event event;
        if (loop.wait(event) != Status::ok)
            return 1;
        if (stopping(event))
            return loop.flush() == Status::ok ? 0 : 1;
        if (event.kind != Kind::request)
            return 1;
        UniqueHandle attached(event.memory);
        loop.respond(event.token(), adjust(clock, device, event));
    }
}
