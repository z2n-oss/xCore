#pragma once
#include "protocol/files.hpp"
#include <xc/memory.hpp>
#include <bit>
#include <xc/result.hpp>
#include <xc/text.hpp>

namespace services::fs {
using namespace xc;

inline constexpr unsigned root = 0, boot_directory = 1;
inline constexpr unsigned capacity = 64, missing = ~0u;
inline constexpr usize file_size = page_size;

struct Name {
    const char *data;
    usize size;

    static Result<Name> component(const char *start) {
        // Both the wire adapter and reattachment check the terminator.
        auto *end = start;
        while (*end && *end != '/')
            ++end;
        const auto size = usize(end - start);
        if (size >= name_size)
            return std::unexpected(Status::too_large);
        if (!size || (start[0] == '.' && (size == 1 || (size == 2 && start[1] == '.'))))
            return std::unexpected(Status::invalid);
        return Name{start, size};
    }

    bool matches(const char (&name)[name_size]) const {
        if (name[size])
            return false;
        for (usize i = 0; i < size; ++i)
            if (name[i] != data[i])
                return false;
        return true;
    }
};

enum class Type : u8 { empty, file, directory };
enum class Write { replace, append };

// Borrowed until the next mutation.
struct View {
    Name name;
    Type type;
    Bytes bytes;
};

// One aligned store publishes everything that can change while a slot
// is live. Only a vacant slot may receive a different name or parent.
struct alignas(u64) Record {
    Type type;
    u8 parent;
    u8 bank;
    u8 name_length;
    u32 length;
};

static_assert(sizeof(Record) == sizeof(u64) && __atomic_always_lock_free(sizeof(Record), nullptr));

struct StorageSlot {
    Record record;
    char name[name_size];

    Record current() const {
        Record result;
        __atomic_load(&record, &result, __ATOMIC_ACQUIRE);
        return result;
    }

    void publish(Record next) { __atomic_store(&record, &next, __ATOMIC_RELEASE); }
};

// Init retains these pages. No process address or derived index
// belongs here. The first page contains all directory metadata.
struct Store {
    static constexpr u64 signature = 0x0153464d545843;
    static constexpr u64 formatting = ~signature;
    u64 magic;
    StorageSlot slots[capacity];
    alignas(page_size) u8 data[capacity][2][file_size];
};

static_assert(offsetof(Store, data) == page_size);
static_assert(capacity == sizeof(u64) * 8);

class Tree {
    Store &store_;
    u64 occupied_{};
    u64 children_[capacity]{};

    explicit Tree(Store &store) : store_(store) {}

    static constexpr u64 bit(unsigned id) { return u64{1} << id; }

    static unsigned first(u64 mask) { return mask ? unsigned(std::countr_zero(mask)) : missing; }

    void link(unsigned id, unsigned parent) {
        occupied_ |= bit(id);
        if (id != root)
            children_[parent] |= bit(id);
    }

    void insert(unsigned id, unsigned parent, Name name, Type type, Bytes content) {
        auto &slot = store_.slots[id];
        memcpy(slot.name, name.data, name.size);
        slot.name[name.size] = 0;
        if (content.size)
            memcpy(store_.data[id][0], content.data, content.size);
        slot.publish({type, u8(parent), 0, u8(name.size), u32(content.size)});
        link(id, parent);
    }

    bool restore() {
        // Rebuild only from committed records. Empty slots may still
        // contain names and payloads from interrupted operations.
        for (unsigned id = 0; id < capacity; ++id) {
            const auto &slot = store_.slots[id];
            const auto r = slot.current();
            if (r.type == Type::empty) {
                if (id <= boot_directory)
                    return false;
                continue;
            }
            if (r.type == Type::file) {
                if (r.bank > 1 || r.length > file_size)
                    return false;
            } else if (r.type != Type::directory || r.length || r.bank)
                return false;
            if (r.parent >= capacity || r.parent == boot_directory || r.name_length >= name_size ||
                slot.name[r.name_length])
                return false;
            if (id == root) {
                if (r.type != Type::directory || r.parent != root || r.name_length != 1 ||
                    slot.name[0] != '/')
                    return false;
            } else {
                auto name = Name::component(slot.name);
                if (!name || name->size != r.name_length || child(r.parent, *name) != missing)
                    return false;
                if (id == boot_directory &&
                    (r.type != Type::directory || r.parent != root || !equal(slot.name, "boot")))
                    return false;
            }
            link(id, r.parent);
        }
        // A cycle or a child of a file or missing parent is unreachable.
        u64 pending = bit(root), reached = 0;
        while (pending) {
            auto id = first(pending);
            pending &= pending - 1;
            reached |= bit(id);
            if (record(id).type == Type::directory)
                pending |= children_[id] & ~reached;
        }
        return reached == occupied_;
    }

  public:
    Tree(const Tree &) = delete;
    Tree(Tree &&) = default;

    [[nodiscard]] static Result<Tree> attach(void *memory, usize size) {
        if (!memory || size < sizeof(Store) || reinterpret_cast<usize>(memory) % alignof(Store))
            return std::unexpected(Status::invalid);
        auto &store = *static_cast<Store *>(memory);
        Tree tree(store);
        const auto magic = __atomic_load_n(&store.magic, __ATOMIC_ACQUIRE);
        if (magic == Store::signature) {
            if (!tree.restore())
                return std::unexpected(Status::invalid);
            return tree;
        }
        if (!magic) {
            for (auto &slot : store.slots)
                if (slot.current().type != Type::empty)
                    return std::unexpected(Status::invalid);
            __atomic_exchange_n(&store.magic, Store::formatting, __ATOMIC_ACQ_REL);
        } else if (magic != Store::formatting)
            return std::unexpected(Status::invalid);
        // A replacement may encounter interrupted initialization. Leave
        // all file data demand-paged until a writer supplies its bytes.
        memset(store.slots, 0, sizeof(store.slots));
        tree.insert(root, root, {"/", 1}, Type::directory, {});
        tree.insert(boot_directory, root, {"boot", 4}, Type::directory, {});
        tree.insert(2, root, {"tmp", 3}, Type::directory, {});
        __atomic_store_n(&store.magic, Store::signature, __ATOMIC_RELEASE);
        return tree;
    }

    unsigned child(unsigned parent, Name name) const {
        for (u64 mask = children_[parent]; mask; mask &= mask - 1) {
            const auto id = first(mask);
            if (name.matches(store_.slots[id].name))
                return id;
        }
        return missing;
    }

    unsigned next(unsigned parent, u64 cursor) const {
        return cursor < capacity ? first(children_[parent] & (~u64{} << cursor)) : missing;
    }

    Record record(unsigned id) const { return store_.slots[id].current(); }

    View view(unsigned id) const {
        const auto r = record(id);
        return {
            {store_.slots[id].name, r.name_length}, r.type, {store_.data[id][r.bank], r.length}};
    }

    Status erase(unsigned id, Type type) {
        const auto current = record(id);
        if (current.type != type)
            return type == Type::directory ? Status::not_directory : Status::is_directory;
        if (children_[id])
            return Status::not_empty;
        const auto parent = current.parent;
        store_.slots[id].publish({});
        children_[parent] &= ~bit(id);
        occupied_ &= ~bit(id);
        return Status::ok;
    }

    Status create(unsigned parent, Name name, Type type, Bytes bytes) {
        const auto id = first(~occupied_);
        if (id == missing)
            return Status::limit;
        if (bytes.size > file_size)
            return Status::too_large;
        insert(id, parent, name, type, bytes);
        return Status::ok;
    }

    Status write(unsigned id, Bytes bytes, Write mode) {
        auto r = record(id);
        if (r.type == Type::directory)
            return Status::is_directory;
        // Appends only touch the hidden suffix. A replacement writes to
        // the other bank. Neither can disturb the published prefix.
        if (mode == Write::replace) {
            r.bank ^= 1;
            r.length = 0;
        }
        if (bytes.size > file_size - r.length)
            return Status::too_large;
        if (bytes.size)
            memcpy(store_.data[id][r.bank] + r.length, bytes.data, bytes.size);
        r.length += bytes.size;
        store_.slots[id].publish(r);
        return Status::ok;
    }
};
} // namespace services::fs
