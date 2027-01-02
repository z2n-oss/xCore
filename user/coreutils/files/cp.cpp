#include "edit.hpp"
#include "client/file_io.hpp"

using namespace services;

namespace {
Status copy_file(const fs::Target &from, const fs::Target &to) {
    const auto source = fs::open(from, fs::readable);
    if (!source)
        return source.error();
    const auto input = fs::attributes(from.port, source->get());
    if (!input)
        return input.error();

    // Bind without truncating. Both leases pin the selected objects across
    // name changes, including replacement of a symlink or hard link.
    const auto flags =
        fs::with_mode(fs::writable | fs::create, input->mode & ~file_creation_mask());
    const auto destination = fs::open(to, flags);
    if (!destination)
        return destination.error();
    const auto output = fs::attributes(to.port, destination->get());
    if (!output)
        return output.error();
    if (from.port == to.port && input->inode == output->inode)
        return Status::conflict;
    if (output->size) {
        if (const auto rc = fs::clear(to.port, destination->get()); rc != Status::ok)
            return rc;
    }

    // Stop at the original extent even if a writer keeps appending.
    char buffer[page_size];
    for (u64 offset = 0; offset < input->size;) {
        const auto count = min(input->size - offset, sizeof(buffer));
        const auto part =
            fs::transfer(from.port, source->get(), FileOp::read_at, buffer, count, offset);
        if (!part)
            return part.error();
        if (!part->count)
            return Status::conflict; // The source shrank before the last read.
        for (usize done = 0; done < part->count;) {
            const auto written = fs::transfer(to.port, destination->get(), FileOp::write_at,
                                              buffer + done, part->count - done, offset + done);
            if (!written)
                return written.error();
            if (!written->count)
                return Status::fault;
            done += written->count;
        }
        offset += part->count;
    }
    return Status::ok;
}
} // namespace

int app_main(const abi::Startup &startup) {
    cli::Arguments args(startup);
    return cli::pair(args, copy_file, "cp SOURCE DESTINATION");
}
