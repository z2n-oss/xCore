#pragma once
#include "discovery.hpp"
#include "protocol/files.hpp"
#include <xc/events.hpp>
#include <xc/memory.hpp>
#include <xc/objects.hpp>
#include <xc/text.hpp>
#include <xc/program.hpp>

namespace services::fs {
// Borrow both strings until encoding. Relative names are joined only when
// writing the request, so two-path calls never need two path-sized buffers.
struct Target {
    Handle port;
    const char *path;
    Slot mount;
    const char *parent{};

    usize bytes() const {
        const auto prefix = parent ? xc::detail::bounded_length(parent, max_path) : 0;
        return prefix + (*path != '/') + xc::detail::bounded_length(path, max_path) + 1;
    }

    void copy(char *to, usize n) const {
        if (parent) {
            for (auto *p = parent; *p; ++p) {
                *to++ = *p;
                --n;
            }
        }
        if (*path != '/') {
            *to++ = '/';
            --n;
        }
        memcpy(to, path, n);
    }
};

// A diskless system uses the volatile owner's synthetic root. On a
// mounted system each service sees complete names, including its anchor.
// A missing /tmp or /boot grant never falls through to the root owner.
inline Result<Target> route(const char *path, Handle temporary, Handle root,
                            const char *directory = "/") {
    if (!path)
        return std::unexpected(Status::fault);
    if (!*path)
        return std::unexpected(Status::missing);
    // A non-root physical directory selects the owner of a relative
    // walk. Leave every remaining component for its search checks.
    const auto *relative = *path != '/' && !equal(directory, "/") ? path : nullptr;
    if (relative)
        path = directory;
    // Only the namespace root is an unconditional fixed point for both
    // dot components. Keep all other components for the owner's walk.
    for (;;) {
        while (path[0] == '/' && path[1] == '/')
            ++path;
        const auto *p = path + (*path == '/');
        if (*p != '.')
            break;
        ++p;
        if (*p == '.')
            ++p;
        if (*p != '/')
            break;
        path = p;
    }
    const auto mount = [&](const char *component) {
        const auto *p = path + (*path == '/');
        while (*component)
            if (*p++ != *component++)
                return false;
        return !*p || *p == '/';
    };
    const bool local = !root || mount("tmp") || mount("boot");
    const auto port = local ? temporary : root;
    if (!port)
        return std::unexpected(Status::denied);
    return Target{port, relative ? relative : path, local ? Slot::filesystem : Slot::root,
                  relative ? directory : nullptr};
}

inline Result<Target> resolve(const char *path) {
    return route(path, service(Slot::filesystem), service(Slot::root),
                 path && *path != '/' ? working_directory() : "/");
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
        if ((op == FileOp::rename || op == FileOp::link) != bool(other))
            return Status::invalid;
        if (!data)
            return Status::fault;
        const bool symbolic = op == FileOp::symlink;
        if ((symbolic || op == FileOp::readlink) && target.mount != Slot::root)
            return Status::unsupported;
        if (other && other->port != target.port)
            return Status::unsupported;
        // A symbolic link stores uninterpreted text in the first field.
        // Only the second field names an object in this mount.
        if (symbolic) {
            if (!*data)
                return Status::invalid;
            other = &target;
        }
        const auto first =
            symbolic ? xc::detail::bounded_length(data, max_path) + 1 : target.bytes();
        const auto second = other ? other->bytes() : 0;
        if (first > max_path || second > max_path)
            return Status::too_large;
        call = message(op);
        call.args[0] = position;
        const auto size = symbolic ? 0 : xc::detail::bounded_length(data, abi::max_text + 1);
        if (size && op != FileOp::write && op != FileOp::append)
            return Status::invalid;
        const bool extended = output || first > path_size || second > path_size || size > payload;
        if (size > abi::max_text || (extended && target.mount != Slot::root))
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
            if (returns_path(op))
                rights = Rights::read | Rights::write;
            names = mapping.data<char>();
            call.args[2] = first;
            call.args[3] = second;
            bytes = call.text;
        }
        if (symbolic)
            memcpy(names, data, first);
        else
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

    // Only read-only operations may retry with a larger output grant.
    Status fetch(FileOp op, const Target &target, u64 position = 0) {
        if (!returns_path(op))
            return Status::invalid;
        if (const auto rc = encode(op, target, position); rc != Status::ok)
            return rc;
        const auto status = send(target);
        if (status != Status::too_large || handle)
            return status;
        if (const auto rc = encode(op, target, position, "", nullptr, true); rc != Status::ok)
            return rc;
        return send(target);
    }

    // Reply names and link targets omit the terminator.
    // Borrow the bytes only until this request releases its mapping.
    Result<const char *> text(usize count) const {
        const auto *data = call.text;
        if (call.length) {
            if (call.length != count || count > sizeof(call.text))
                return std::unexpected(Status::invalid);
        } else {
            if (!mapping || count > mapping.size())
                return std::unexpected(Status::invalid);
            data = mapping.data<char>();
        }
        if (!count || xc::detail::bounded_length(data, count) != count)
            return std::unexpected(Status::invalid);
        return data;
    }
};
} // namespace services::fs
