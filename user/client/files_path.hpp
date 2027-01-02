#pragma once
#include "discovery.hpp"
#include "protocol/files.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <xc/text.hpp>

namespace services::fs {
// Borrowed until encoding. Relative paths start at the namespace root.
struct Target {
    Handle port;
    const char *path;
    Slot mount;

    usize bytes() const { return xc::detail::bounded_length(path, max_path) + 1 + (*path != '/'); }

    void copy(char *to, usize n) const {
        if (*path != '/') {
            *to++ = '/';
            --n;
        }
        memcpy(to, path, n);
    }
};

inline Result<Target> route(const char *path, Handle root, Handle data) {
    if (!path)
        return std::unexpected(Status::fault);
    if (!*path)
        return std::unexpected(Status::missing);
    const auto *first = path + (*path == '/');
    const bool disk = first[0] == 'd' && first[1] == 'a' && first[2] == 't' && first[3] == 'a' &&
                      (!first[4] || first[4] == '/');
    const auto port = disk ? data : root;
    if (!port)
        return std::unexpected(Status::denied);
    if (disk)
        path = first[4] ? first + 4 : "/";
    return Target{port, path, disk ? Slot::data : Slot::filesystem};
}

inline Result<Target> resolve(const char *path) {
    return route(path, service(Slot::filesystem), service(Slot::data));
}

// Both the exclusive and coroutine clients own this transfer until the
// terminal event. A late peer can only retain its original region.
struct PathCall {
    Message call{};
    UniqueHandle handle;
    Mapping mapping;
    Rights rights{Rights::read};

    Status encode(FileOp op, const Target &target, u64 position = 0, const char *data = "",
                  const Target *other = nullptr, bool output = false) {
        if ((op == FileOp::rename || op == FileOp::link || op == FileOp::symlink) != bool(other))
            return Status::invalid;
        if (other && other->port != target.port)
            return Status::unsupported;
        const auto first = target.bytes();
        const auto second = other ? other->bytes() : 0;
        if (first > max_path || second > max_path)
            return Status::too_large;
        call = message(op);
        call.args[0] = position;
        const auto size = xc::detail::bounded_length(data, abi::max_text + 1);
        if (size && op != FileOp::write && op != FileOp::append)
            return Status::invalid;
        const bool extended = output || first > path_size || second > path_size || size > payload;
        if (size > abi::max_text || (extended && target.mount != Slot::data))
            return Status::too_large;
        auto *names = call.text;
        auto *bytes = call.text + path_size;
        if (extended) {
            const auto pages = align_up(first + second) / page_size;
            auto memory = create_memory(pages);
            if (!memory)
                return memory.error();
            auto view = Mapping::map(memory->get(), true);
            if (!view)
                return view.error();
            handle = std::move(*memory);
            mapping = std::move(*view);
            if (op == FileOp::list)
                rights = Rights::read | Rights::write;
            names = mapping.data<char>();
            call.args[2] = first;
            call.args[3] = second;
            bytes = call.text;
        }
        target.copy(names, first);
        if (other)
            other->copy(names + (extended ? first : path_size), second);
        if (size)
            memcpy(bytes, data, size);
        call.length = size;
        return Status::ok;
    }

    Status send(const Target &target) {
        const auto result = request(target.port, call, handle.get(), rights);
        if (result.status == Status::ok)
            call = result.message;
        return result.status;
    }
};
} // namespace services::fs
