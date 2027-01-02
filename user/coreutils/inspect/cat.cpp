#include "coreutils/command.hpp"
#include "client/file_io.hpp"

using namespace services;

namespace {
enum class Line { empty, partial, complete };

Status display(const fs::Target &target, Line &tail) {
    // Keep the selected file open across reads, even if its name is replaced.
    const auto lease = fs::open(target, fs::readable);
    if (!lease)
        return lease.error();

    // Read by file pages. Only the console needs terminal-sized fragments.
    // Bound a concurrent append to the extent observed on this lease.
    const auto size = fs::extent(target.port, lease->get());
    if (!size)
        return size.error();
    char chunk[page_size];
    for (u64 offset = 0; offset < *size;) {
        const auto bytes = min(sizeof(chunk), *size - offset);
        const auto part =
            fs::transfer(target.port, lease->get(), FileOp::read_at, chunk, bytes, offset);
        if (!part)
            return part.error();
        const auto count = part->count;
        if (!offset && count >= 4 && memcmp(chunk, "\177ELF", 4) == 0) {
            tail = Line::complete;
            return println("ELF64 executable");
        }
        if (count) {
            if (const auto rc = print_bytes(chunk, count); rc != Status::ok)
                return rc;
            tail = chunk[count - 1] == '\n' ? Line::complete : Line::partial;
        }
        if (!count)
            break;
        offset += count;
    }
    return Status::ok;
}
} // namespace

int app_main(const abi::Startup &startup) {
    cli::Arguments args(startup);
    if (args.empty())
        return cli::usage("cat PATH [PATH ...]");
    auto tail = Line::empty;
    Status rc = Status::ok;
    while (!args.empty()) {
        const auto target = args.target();
        rc = target ? display(*target, tail) : target.error();
        if (rc != Status::ok)
            break;
    }
    // Preserve concatenation between files. Keep diagnostics and the
    // serial prompt on their own line after an unterminated final chunk.
    if (tail == Line::partial || (tail == Line::empty && rc == Status::ok)) {
        const auto output = print("\n");
        if (rc == Status::ok)
            rc = output;
    }
    return cli::finish(rc);
}
