// Only the mixed-load test archive installs this ordinary background client.
#include "bench/measure.hpp"
#include "client/files.hpp"
#include "protocol/echo.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;

// The shell changes the phase through tmpfs. An unavailable Echo service
// must not block a successful file request, or the reverse.
Result<char> exchange(EventLoop &loop, const Message &read, Handle region, u64 value,
                      Deadline until) {
    const auto echo = loop.post(service(Slot::echo), 0, message(EchoOp::check_memory), region);
    const auto file = loop.post(service(Slot::filesystem), 0, read);
    if (!echo || !file)
        return std::unexpected(Status::busy);
    bool granted = false, disconnected = false;
    char phase{};
    for (unsigned i = 0; i < 2; ++i) {
        Event e;
        if (loop.wait_until(e, until) != Status::ok || e.kind != Kind::response || e.memory)
            return std::unexpected(Status::invalid);
        if (e.ticket() == *echo && !granted) {
            disconnected = e.status == Status::peer_closed;
            granted = disconnected || (e.status == Status::ok && e.message.args[0] == value &&
                                       e.message.args[1] == u64(Status::denied));
        } else if (e.ticket() == *file && !phase) {
            if (e.status == Status::peer_closed)
                phase = '-';
            else if (e.status == Status::ok && e.message.length == 1)
                phase = e.message.text[0];
        }
    }
    if (!granted || !phase)
        return std::unexpected(Status::invalid);
    return disconnected ? 'X' : phase;
}

constexpr usize window = 4096;
u64 latency[window];

bool exercise() {
    auto region = create_memory(1);
    auto data = Mapping::allocate(1);
    auto read = fs::encode(FileOp::read, "/tmp/phase", 0);
    if (!region || !data || !read)
        return false;
    auto grant = Mapping::map(region->get(), true);
    if (!grant)
        return false;
    auto &word = *data->data<volatile u64>();
    word = 0;
    EventLoop loop;
    const auto until = Deadline::after(30000);
    u64 count = 0, grants = 0;
    char reported{};
    while (until.remaining_ns()) {
        auto before = clock_ns();
        auto copy = data->snapshot();
        if (!copy)
            return false;
        word = count + 1;
        if (*copy->data<u64>() != count)
            return false;
        *grant->data<u64>() = word;
        auto result = exchange(loop, *read, region->get(), count + 1, until);
        if (!result)
            return false;
        const auto phase = *result;
        grants += phase != 'X';
        latency[count++ % window] = clock_ns() - before;
        if (phase == 'Q') {
            const auto size = min(count, window);
            const auto p = benchmark::percentiles(latency, size);
            Text<fs::payload + 1> report;
            report.append("done n=")
                .decimal(count)
                .append(" grants=")
                .decimal(grants)
                .append(" p50=")
                .decimal(p.p50)
                .append(" p99=")
                .decimal(p.p99)
                .append(" max=")
                .decimal(latency[size - 1]);
            return !report.truncated() &&
                   fs::edit(FileOp::write, "/tmp/progress", report.c_str()) == Status::ok;
        }
        if (phase != '-' && phase != reported) {
            char marker[] = {phase, 0};
            auto rc = fs::edit(FileOp::write, "/tmp/progress", marker);
            if (rc == Status::ok)
                reported = phase;
            else if (rc != Status::peer_closed)
                return false;
        }
        if (phase == '-' || phase == 'X')
            sleep_ms(1);
    }
    return false;
}
} // namespace

int app_main(const xc::abi::Startup &) {
    return exercise() ? 0 : 1;
}
