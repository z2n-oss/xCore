// Test volume only. The host may replace tmpfs between fill and drain.
#include "client/console.hpp"
#include "client/async.hpp"
#include "client/lifecycle.hpp"
#include <xc/objects.hpp>

namespace {
using namespace services;

constexpr auto directory = "/tmp/check";
constexpr auto payload = "/tmp/check/data";
constexpr usize entries = 257;
constexpr usize size = 5 * page_size + 31;
constexpr u64 far = (u64{1} << 40) + 17;

bool names(FileOp op) {
    for (usize i = 0; i < entries; ++i) {
        Text<fs::path_size> path;
        path.append(directory).append('/').decimal(i);
        if (fs::edit(op, path.c_str(), "") != Status::ok)
            return false;
    }
    return true;
}

bool contents(bool create) {
    const auto port = service(Slot::filesystem);
    auto lease = create_lease(port);
    auto region = create_memory(align_up(size) / page_size);
    if (!lease || !region)
        return false;
    auto data = Mapping::map(region->get(), true);
    auto open = fs::encode(FileOp::open, payload, lease->get().value);
    if (!data || !open)
        return false;
    open->args[1] = fs::access_mask | (create ? fs::create | fs::exclusive : 0);
    if (request(port, *open).status != Status::ok)
        return false;

    auto m = message(create ? FileOp::write_at : FileOp::read_at);
    m.args[0] = lease->get().value;
    m.args[2] = size;
    if (create) {
        for (usize i = 0; i < size; ++i)
            data->data()[i] = u8(i);
        const auto result = request(port, m, region->get());
        if (result.status != Status::ok || result.message.args[0] != size || result.message.length)
            return false;
        // A short grant cannot turn a failed overwrite into a partial edit.
        data->data()[0] = 77;
        m.args[2] = data->size() + 1;
        if (request(port, m, region->get()).status == Status::ok)
            return false;
        m.args[1] = far;
        m.args[2] = m.length = 4;
        memcpy(m.text, "tail", 4);
        return request(port, m).status == Status::ok;
    }
    EventLoop loop;
    async::Executor exec(loop);
    const auto read = [&](Deadline until) {
        return exec.run<1, 1024>(
            [&] {
                return fs::transfer_async(exec, port, lease->get(), FileOp::read_at, data->data(),
                                          size, 0, until);
            },
            ClientEvents{});
    };
    if (read(Deadline::at_ns(0)) != std::unexpected(Status::timeout))
        return false;
    const auto result = read(Deadline::after(2000));
    if (!result || result->count != size || result->offset)
        return false;
    for (usize i = 0; i < size; ++i)
        if (data->data()[i] != u8(i))
            return false;
    if (fs::edit(FileOp::remove, payload, "") != Status::ok || fs::stat(payload))
        return false;
    m.args[1] = far - 7;
    m.args[2] = 11;
    const auto last = request(port, m);
    return last.status == Status::ok && last.message.length == 11 &&
           !memcmp(last.message.text, "\0\0\0\0\0\0\0tail", 11);
}

bool fill() {
    return fs::edit(FileOp::mkdir, directory, "") == Status::ok && names(FileOp::create) &&
           contents(true);
}

bool drain() {
    const auto info = fs::stat(payload);
    if (!info || info->size != far + 4)
        return false;
    u64 cursor = 0;
    usize count = 0;
    do {
        auto page = fs::list(directory, cursor);
        if (!page)
            return false;
        count += page->count;
        cursor = page->next;
    } while (cursor);
    return count == entries + 1 && contents(false) && names(FileOp::remove) &&
           fs::edit(FileOp::rmdir, directory, "") == Status::ok;
}
} // namespace

int app_main(const xc::abi::Startup &program) {
    const auto cycle = equal(program.arguments(), "cycle");
    const auto grow = equal(program.arguments(), "fill");
    const auto clean = equal(program.arguments(), "drain");
    if ((cycle || grow) && !fill()) {
        line("TMPFS FILL FAIL");
        return 1;
    }
    if ((cycle || clean) && !drain()) {
        line("TMPFS DRAIN FAIL");
        return 2;
    }
    if (!cycle && !grow && !clean)
        return 3;
    line(cycle ? "TMPFS CYCLE PASS" : grow ? "TMPFS FILL PASS" : "TMPFS DRAIN PASS");
    return 0;
}
