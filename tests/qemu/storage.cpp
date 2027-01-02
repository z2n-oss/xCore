// Available only on the disposable storage test image.
#include "client/console.hpp"
#include "client/file_io.hpp"
#include "client/files.hpp"

namespace {
using namespace services;
constexpr auto directory = "/data/records";
constexpr auto detached = "/data/open";
constexpr auto progress = "/tmp/storage-stage";

// Exercise a name larger than one message, including the list reply.
Text<fs::long_name_size> filename(bool staged) {
    Text<fs::long_name_size> path;
    path.append(directory).append('/');
    for (unsigned i = 0; i < 64; ++i)
        path.append("界");
    path.append(staged ? ".part" : ".bin");
    return path;
}

bool binary(bool create) {
    const auto destination = filename(false);
    const auto source = filename(create);
    const auto input = fs::resolve(source.c_str());
    if (!input)
        return false;
    const auto port = input->port;
    auto lease = create_lease(port);
    const auto flags = create ? fs::access_mask | fs::create | fs::exclusive : fs::readable;
    if (!lease || fs::open(*input, lease->get(), flags) != Status::ok)
        return false;
    u8 data[page_size + 513];
    const auto pattern = [](usize i) { return u8(i ^ (i >> 8)); };
    if (create) {
        for (usize i = 0; i < sizeof(data); ++i)
            data[i] = pattern(i);
        const auto written =
            fs::transfer(port, lease->get(), FileOp::write_at, data, sizeof(data), 0);
        if (!written || written->count != sizeof(data) ||
            fs::rename(source.c_str(), destination.c_str()) != Status::ok)
            return false;
    }
    const auto page = fs::list(directory, 0);
    if (!page || page->count != 1 || !page->next || page->rows[0].size != sizeof(data) ||
        !equal(page->rows[0].name, destination.c_str() + length(directory) + 1))
        return false;
    const auto end = fs::list(directory, page->next);
    if (!end || end->next || end->count)
        return false;
    memset(data, 0, sizeof(data));
    const auto read = fs::transfer(port, lease->get(), FileOp::read_at, data, sizeof(data), 0);
    if (!read || read->count != sizeof(data))
        return false;
    for (usize i = 0; i < sizeof(data); ++i)
        if (data[i] != pattern(i))
            return false;
    return true;
}

// Keep one description alive while the host replaces both services. The
// rendezvous travels through tmpfs and never needs the recovering volume.
bool hold() {
    const auto target = fs::resolve(detached);
    if (!target)
        return false;
    auto lease = create_lease(target->port);
    if (!lease ||
        fs::open(*target, lease->get(), fs::access_mask | fs::create | fs::exclusive) != Status::ok)
        return false;
    char bytes[] = "original";
    const auto write =
        fs::transfer(target->port, lease->get(), FileOp::write_at, bytes, sizeof(bytes), 0);
    if (!write || write->count != sizeof(bytes) || fs::remove(*target, false) != Status::ok ||
        fs::sync(target->port) != Status::ok ||
        fs::edit(FileOp::write, progress, "held") != Status::ok)
        return false;
    const auto limit = Deadline::after(30000);
    while (limit.remaining_ns()) {
        const auto command = fs::read(progress, 0);
        if (!command)
            return false;
        if (command->length == 6 && !memcmp(command->text, "resume", 6)) {
            memset(bytes, 0, sizeof(bytes));
            const auto read =
                fs::transfer(target->port, lease->get(), FileOp::read_at, bytes, sizeof(bytes), 0);
            return read && read->count == sizeof(bytes) &&
                   !memcmp(bytes, "original", sizeof(bytes));
        }
        sleep_ms(10);
    }
    return false;
}
} // namespace

int app_main(const xc::abi::Startup &program) {
    if (service(Slot::block) || service(Slot::volume_state) || service(Slot::device) ||
        !service(Slot::root))
        return 1;
    if (equal(program.arguments(), "hold")) {
        const bool ok = hold();
        return fs::edit(FileOp::write, progress, ok ? "done" : "failed") == Status::ok && ok ? 0
                                                                                             : 2;
    }
    const bool create = equal(program.arguments(), "create");
    if ((!create && !equal(program.arguments(), "verify")) || !binary(create))
        return 3;
    line("STORAGE PASS");
    return 0;
}
