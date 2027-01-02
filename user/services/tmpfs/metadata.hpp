#pragma once
#include "services/files/order.hpp"
#include "protocol/files.hpp"
#include <xc/memory.hpp>
#include <xc/result.hpp>
#include <xc/text.hpp>
#include <compare>

namespace services::fs {
inline constexpr u64 root = 1, boot_directory = 2, temporary = 3;

struct Owner {
    u32 uid, gid;
    u16 mode;

    bool operator==(const Owner &) const = default;
};

constexpr Owner builtin(u64 id) {
    return {0, 0, u16(id == temporary ? 01777 : 0555)};
}

struct Name {
    const char *data;
    usize size;

    static Result<Name> component(const char *start) {
        auto *end = start;
        while (*end && *end != '/')
            ++end;
        const auto size = usize(end - start);
        if (size >= name_size)
            return std::unexpected(Status::too_large);
        if (!size)
            return std::unexpected(Status::invalid);
        return Name{start, size};
    }

    bool self() const { return size == 1 && data[0] == '.'; }

    bool up() const { return size == 2 && data[0] == '.' && data[1] == '.'; }

    std::strong_ordering operator<=>(Name other) const {
        const auto cmp = memcmp(data, other.data, min(size, other.size));
        return cmp ? cmp <=> 0 : size <=> other.size;
    }
};

// Client handles carry a server-assigned immutable key. Archive entries
// use access code zero. RAM IDs never encode a slot, address or page count.
struct FileKey {
    static constexpr u64 last = ~u64{} >> 2;
    u64 value;

    static constexpr FileKey ram(u64 id, u64 access) { return {(id << 2) | access}; }

    static constexpr FileKey boot(u32 id) { return {(u64(id) + 1) << 2}; }

    bool archived() const { return !(value & access_mask); }

    u64 id() const { return value >> 2; }

    bool can_read() const { return archived() || (value & readable); }
};

enum class Type : u8 { file, directory, detached };

// A zero ID is vacant. A detached file retains its ID and block versions
// until the stable listener has observed the last client lease disappear.
struct Record {
    u64 id, parent;
    u64 length, revision, floor;
    Owner owner;
    Type type;
    u8 size;
    char name[name_size];

    void clear() { __atomic_store_n(&id, 0, __ATOMIC_RELEASE); }

    void remove() {
        if (type == Type::directory)
            clear();
        else {
            auto next = Type::detached;
            __atomic_store(&type, &next, __ATOMIC_RELEASE);
        }
    }
};

struct Inode {
    Record record;

    // Transient state, rebuilt on every attach. Directories index names,
    // files index populated blocks. Detached slots form one sparse list.
    Links identity, sibling;
    u64 contents;

    // Only directories count subdirectories and only detached files
    // participate in last-close reclamation. Neither value is durable.
    union {
        u64 directories;
        u64 orphan;
    };
    enum class Visit : u8 { fresh, pending, reached } visit;

    u64 id() const { return record.id; }

    Name name() const { return {record.name, record.size}; }

    bool directory() const { return record.type == Type::directory; }
};

struct Header {
    enum Kind : u64 { vacant, slab, data };

    u64 kind;
    Links resident;
    u64 pending;

    void publish(Kind next) { __atomic_store_n(&kind, u64(next), __ATOMIC_RELEASE); }
};

struct Vacancies {
    u64 occupied, previous, next;
};

inline constexpr usize slots_per_page =
    (page_size - sizeof(Header) - sizeof(Vacancies)) / sizeof(Inode);
static_assert(slots_per_page && slots_per_page <= 64);

struct Slab {
    Vacancies space;
    Inode slots[slots_per_page];
};

struct Block {
    u64 owner, number, revision;
    Links order;
};

inline constexpr usize block_size = page_size - sizeof(Header) - sizeof(Block);

struct alignas(page_size) Page {
    Header header;

    union {
        Slab slab;

        struct {
            Block block;
            u8 bytes[block_size];
        } data;
    };

    u64 number() const { return data.block.number; }
};

static_assert(sizeof(Page) == page_size);

// One owner serializes namespace edits. Publishing a source offset commits
// the entire record and optional removal of a victim. Replay is idempotent.
struct Super {
    static constexpr u64 signature = 0x0453464d545843;
    static constexpr u64 formatting = ~signature;
    u64 magic, serial;

    struct {
        u64 source, victim;
        Record record;
    } edit;

    void publish(u64 source) { __atomic_exchange_n(&edit.source, source, __ATOMIC_ACQ_REL); }
};

static_assert(sizeof(Super) <= page_size);
} // namespace services::fs
