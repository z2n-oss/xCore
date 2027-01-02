#pragma once
#include "protocol/command.hpp"
#include <xc/objects.hpp>
#include <xc/memory.hpp>

namespace services {
// Keep a long command's grant alive until the initial exchange completes.
// The manager receives read access. Only the caller maps writable storage.
inline Result<UniqueHandle> encode_command(Message &call, const char *line, const char *directory) {
    if (!*line || *directory != '/')
        return std::unexpected(Status::invalid);
    const auto n = xc::detail::bounded_length(line, abi::max_args) + 1;
    const auto m = xc::detail::bounded_length(directory, abi::max_directory) + 1;
    if (n > abi::max_args || m > abi::max_directory)
        return std::unexpected(Status::too_large);
    const auto bytes = n + m;
    call = message(ManagerOp::run);
    call.args[2] = file_creation_mask();
    call.args[3] = bytes;
    auto copy = [&](char *target) {
        memcpy(target, line, n);
        memcpy(target + n, directory, m);
    };
    if (bytes <= sizeof(call.text)) {
        call.length = bytes;
        copy(call.text);
        return UniqueHandle{};
    }
    auto memory = create_memory(align_up(bytes) / page_size);
    if (!memory)
        return std::unexpected(memory.error());
    auto view = Mapping::map(memory->get(), true);
    if (!view)
        return std::unexpected(view.error());
    copy(view->data<char>());
    return memory;
}
} // namespace services
