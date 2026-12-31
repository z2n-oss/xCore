#pragma once
#include "protocol/files.hpp"
#include <xc/memory.hpp>
#include <xc/text.hpp>
#include <xc/boot/archive.hpp>

namespace services::fs {
inline constexpr usize file_size = 4096;
inline constexpr unsigned capacity = 64;

enum class Type : u32 { empty, file, directory };

struct Node {
    Type type;
    u32 parent;
    u32 length;
    char name[32];
    char bytes[file_size];
};

struct Slot {
    u32 active;
    Node versions[2];

    const Node &current() const { return versions[__atomic_load_n(&active, __ATOMIC_ACQUIRE) & 1]; }

    Node &stage() { return versions[(active ^ 1) & 1]; }

    void commit() { __atomic_store_n(&active, active ^ 1, __ATOMIC_RELEASE); }
};

// No process-local pointers survive in this region. Each operation mutates
// one slot and publishes one selector after its replacement is complete.
struct Store {
    static constexpr u64 signature = 0x53464d545843;
    u64 magic;
    Slot slots[capacity];

    void attach() {
        if (__atomic_load_n(&magic, __ATOMIC_ACQUIRE) == signature)
            return;
        memset(slots, 0, sizeof(slots));
        const char *names[] = {"/", "boot", "tmp"};
        for (unsigned i = 0; i < 3; ++i) {
            auto &root = slots[i].stage();
            root.type = Type::directory;
            copy_string(root.name, sizeof(root.name), names[i]);
            slots[i].commit();
        }
        __atomic_store_n(&magic, signature, __ATOMIC_RELEASE);
    }
};

static_assert(sizeof(Store) <= backing_pages * page_size);

class FileSystem {
    Store &store_;
    const boot::Archive &archive_;
    static constexpr unsigned boot_directory = 1;
    static constexpr unsigned missing = ~0u;

    unsigned child(unsigned parent, const char *name) const {
        if (parent == boot_directory) {
            for (u32 i = 0; i < archive_.count; ++i)
                if (equal(name, archive_.entries[i].name))
                    return capacity + i;
        } else {
            for (unsigned i = 1; i < capacity; ++i) {
                auto &node = store_.slots[i].current();
                if (node.type != Type::empty && node.parent == parent && equal(name, node.name))
                    return i;
            }
        }
        return missing;
    }

    bool directory(unsigned index) const {
        return index < capacity && store_.slots[index].current().type == Type::directory;
    }

    void describe_entry(unsigned index, Message &out) const {
        const char *name;
        if (index >= capacity) {
            const auto &e = archive_.entries[index - capacity];
            name = e.name;
            out.args[0] = 0;
            out.args[1] = e.size;
        } else {
            const auto &node = store_.slots[index].current();
            name = node.name;
            out.args[0] = node.type == Type::directory;
            out.args[1] = node.length;
        }
        copy_string(out.text, sizeof(out.text), name);
        out.length = length(out.text);
    }

    Status list(unsigned parent, u64 cursor, Message &out) const {
        if (!directory(parent))
            return Status::not_directory;
        if (parent == boot_directory) {
            if (cursor < archive_.count) {
                describe_entry(capacity + cursor, out);
                out.args[2] = cursor + 1;
            }
            return Status::ok;
        }
        for (u64 i = max(cursor, 1); i < capacity; ++i) {
            auto &node = store_.slots[i].current();
            if (node.type == Type::empty || node.parent != parent)
                continue;
            describe_entry(i, out);
            out.args[2] = i + 1;
            break;
        }
        return Status::ok;
    }

    Status read(unsigned index, u64 offset, Message &out) const {
        if (directory(index))
            return Status::is_directory;
        Bytes bytes{};
        if (index >= capacity)
            bytes = archive_.file(index - capacity);
        else {
            const auto &node = store_.slots[index].current();
            bytes = {reinterpret_cast<const u8 *>(node.bytes), node.length};
        }
        if (offset < bytes.size) {
            out.length = min(bytes.size - offset, abi::max_text);
            memcpy(out.text, bytes.data + offset, out.length);
        }
        return Status::ok;
    }

    Status remove(unsigned index, bool is_directory) {
        if (!index || index == boot_directory)
            return Status::read_only;
        if (directory(index) != is_directory)
            return is_directory ? Status::not_directory : Status::is_directory;
        if (is_directory) {
            for (u32 i = 1; i < capacity; ++i) {
                const auto &n = store_.slots[i].current();
                if (n.type != Type::empty && n.parent == index)
                    return Status::not_empty;
            }
        }
        auto &slot = store_.slots[index];
        slot.stage().type = Type::empty;
        slot.commit();
        return Status::ok;
    }

    Status update(unsigned parent, unsigned index, const char *name, const Message &m) {
        const auto op = FileOp(m.op);
        const bool create = index == missing;
        if (op != FileOp::mkdir && op != FileOp::create && op != FileOp::write &&
            op != FileOp::append)
            return Status::unsupported;
        if (m.length > payload)
            return Status::too_large;
        if (create) {
            for (u32 i = 2; i < capacity; ++i) {
                if (store_.slots[i].current().type == Type::empty) {
                    index = i;
                    break;
                }
            }
            if (index == missing)
                return Status::limit;
        } else {
            if (op == FileOp::mkdir)
                return Status::conflict;
            if (directory(index))
                return Status::is_directory;
            if (op == FileOp::create)
                return Status::ok;
        }
        auto &slot = store_.slots[index];
        auto &next = slot.stage();
        const auto &old = slot.current();
        const auto prefix = !create && op == FileOp::append ? old.length : 0;
        if (prefix > file_size || m.length > file_size - prefix)
            return Status::too_large;
        next.type = op == FileOp::mkdir ? Type::directory : Type::file;
        next.parent = parent;
        copy_string(next.name, sizeof(next.name), name);
        next.length = prefix + m.length;
        if (prefix)
            memcpy(next.bytes, old.bytes, prefix);
        if (m.length)
            memcpy(next.bytes + prefix, m.text + path_size, m.length);
        slot.commit();
        return Status::ok;
    }

  public:
    FileSystem(Store &store, const boot::Archive &archive) : store_(store), archive_(archive) {
        store_.attach();
    }

    Status handle(const Message &m, Message &out) {
        out = {};
        char path[path_size];
        memcpy(path, m.text, sizeof(path));
        if (path[0] != '/' || path[path_size - 1])
            return Status::invalid;
        auto *name = path + 1;
        unsigned parent = 0;
        unsigned index = 0;
        while (*name) {
            auto *end = name;
            while (*end && *end != '/')
                ++end;
            const bool last = !*end;
            *end = 0;
            if (name == end || equal(name, ".") || equal(name, ".."))
                return Status::invalid;
            if (usize(end - name) >= sizeof(Node::name))
                return Status::too_large;
            index = child(parent, name);
            if (last)
                break;
            if (index == missing)
                return Status::missing;
            if (!directory(index))
                return Status::not_directory;
            parent = index;
            name = end + 1;
            if (!*name)
                return Status::invalid;
        }
        const auto op = FileOp(m.op);
        if (op == FileOp::stat || op == FileOp::list || op == FileOp::read) {
            if (index == missing)
                return Status::missing;
            if (op == FileOp::read)
                return read(index, m.args[0], out);
            if (op == FileOp::list)
                return list(index, m.args[0], out);
            describe_entry(index, out);
            return Status::ok;
        }
        if (parent == boot_directory || index == boot_directory || !index)
            return Status::read_only;
        if (op == FileOp::remove || op == FileOp::rmdir) {
            if (index == missing)
                return Status::missing;
            return remove(index, op == FileOp::rmdir);
        }
        return update(parent, index, name, m);
    }
};
} // namespace services::fs
