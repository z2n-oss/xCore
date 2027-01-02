#pragma once
#include "manager.hpp"
#include <xc/program.hpp>
#include <xc/result.hpp>

namespace services {
// A run payload consists of the command line and an absolute directory,
// each with its own terminator. Inline and mapped bytes use the same wire
// format. Decode only a private snapshot of the sender's data.
struct RunPayload {
    static constexpr usize capacity = abi::max_args + abi::max_directory;
    char *line;
    const char *directory;

    static Result<RunPayload> decode(char *payload, usize size) {
        if (size < 4 || size > capacity)
            return std::unexpected(Status::invalid);
        const auto n = xc::detail::bounded_length(payload, min(size, abi::max_args));
        if (!n || n == abi::max_args || n + 2 >= size)
            return std::unexpected(Status::invalid);
        const auto *directory = payload + n + 1;
        const auto bytes = size - n - 1;
        if (bytes > abi::max_directory || *directory != '/' ||
            xc::detail::bounded_length(directory, bytes) != bytes - 1)
            return std::unexpected(Status::invalid);
        return RunPayload{payload, directory};
    }
};
} // namespace services
