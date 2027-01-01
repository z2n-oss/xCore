// Linked only into the alternative shell in the adoption test volume.
// Exercise the real foreground client while a second thread holding the
// same control badge interrupts the manager and its outstanding requests.
#include "client/console.hpp"
#include "client/manager.hpp"
#include "protocol/fault.hpp"
#include <xc/thread.hpp>

namespace {
using namespace services;

struct Running {
    u64 manager{}, application{};
};

Running snapshot() {
    Running result;
    u64 cursor{};
    do {
        const auto row = manager::task(cursor);
        if (!row)
            return {};
        if (equal(row->name(), "manager"))
            result.manager = row->pid();
        if (row->application() && equal(row->name(), "spin")) {
            if (result.application)
                return {};
            result.application = row->pid();
        }
        cursor = row->next();
    } while (cursor);
    return result;
}

bool interrupt_manager(u64 serial) {
    EventLoop loop;
    auto query = message(ManagerOp::wait_ready);
    query.args[0] = serial;
    copy_string(query.text, sizeof(query.text), "serial");
    const auto port = service(Slot::manager);
    const auto pending = loop.post(port, 0, query);
    const auto crash = loop.post(port, 0, message(FaultOp::crash));
    if (!pending || !crash)
        return false;
    bool control = false, fault = false;
    for (unsigned i = 0; i < 2; ++i) {
        Event event;
        if (loop.wait(event, 2000) != Status::ok ||
            manager::outcome(event.status) != Status::interrupted)
            return false;
        control |= event.ticket() == *pending;
        fault |= event.ticket() == *crash;
    }
    return control && fault;
}

bool check() {
    const auto limit = Deadline::after(5000);
    Running prior{};
    while (limit.remaining()) {
        sleep_ms(1);
        const auto current = snapshot();
        if (!current.application || !current.manager)
            continue;
        if (prior.manager) {
            if (current.manager != prior.manager)
                return current.application == prior.application;
            continue;
        }
        const auto serial = manager::unit(ManagerOp::unit_status, "serial");
        if (!serial || !serial->pid() || !interrupt_manager(serial->pid()))
            return false;
        prior = current;
    }
    return false;
}

struct Driver {
    Thread worker;

    Driver() {
        if (worker.start([](void *) -> i32 {
                line(check() ? "ADOPTION recovered" : "ADOPTION FAILED");
                return 0;
            }) != Status::ok)
            line("ADOPTION thread failed");
    }
} driver;
} // namespace
