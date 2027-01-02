#include "accounts.hpp"
#include <xc/heap.hpp>
#include <xc/memory.hpp>
#include <xc/text.hpp>
#include <monocypher.h>
#include <new>

namespace services::identity {
namespace {
using detail::Verifier;

bool canonical(const char *name) {
    if (!valid_name(name))
        return false;
    for (usize i = length(name) + 1; i < name_size; ++i)
        if (name[i])
            return false;
    return true;
}

bool before(const char *lhs, const char *rhs) {
    while (*lhs && *lhs == *rhs) {
        ++lhs;
        ++rhs;
    }
    return *lhs < *rhs;
}

// A fallible, grow-only sequence. Only the initialized prefix is serialized.
// The native freestanding toolchain has no hosted vector or algorithms.
template <class T, bool Sensitive = false> struct Array {
    static_assert(__is_trivial(T));
    UniqueResource<T *, free_bytes> storage;
    usize count{}, capacity{};

    ~Array() { clear_sensitive(); }

    void clear_sensitive() {
        if constexpr (Sensitive)
            wipe(storage.get(), count * sizeof(T));
    }

    T &operator[](usize n) { return storage.get()[n]; }

    const T &operator[](usize n) const { return storage.get()[n]; }

    bool reserve(usize required) {
        if (required <= capacity)
            return true;
        const usize limit = SIZE_MAX / sizeof(T);
        if (required > limit)
            return false;
        const usize slots = max(required, capacity <= limit / 2 ? capacity * 2 : required);
        auto *bytes = allocate_bytes(slots * sizeof(T));
        if (!bytes)
            return false;
        auto *next = ::new (bytes) T[slots];
        if (count)
            memcpy(next, storage.get(), count * sizeof(T));
        clear_sensitive();
        storage.reset(next);
        capacity = slots;
        return true;
    }

    // reserve precedes every edit. Commit only after all allocations succeeded.
    void insert(usize index, T value) {
        auto *p = storage.get() + index;
        if (index < count)
            memmove(p + 1, p, (count - index) * sizeof(T));
        *p = value;
        ++count;
    }

    usize lower(auto less) const {
        usize first = 0, last = count;
        while (first != last) {
            const usize mid = first + (last - first) / 2;
            if (less((*this)[mid]))
                first = mid + 1;
            else
                last = mid;
        }
        return first;
    }
};

// IDs are strictly increasing, so sparse IDs cost nothing. The secondary
// name order contains dense positions, never IDs or heap pointers.
template <class T> struct Directory {
    Array<T> rows;
    Array<u32> names;

    static u32 id(const User &row) { return row.uid; }

    static u32 id(const Group &row) { return row.gid; }

    u32 next() const { return rows.count ? id(rows[rows.count - 1]) + 1 : 1; }

    const T *find(u32 key) const {
        const auto i = rows.lower([&](const auto &row) { return id(row) < key; });
        return i < rows.count && id(rows[i]) == key ? &rows[i] : nullptr;
    }

    usize position(const char *name) const {
        return names.lower([&](u32 index) { return before(rows[index].name, name); });
    }

    const T *find(const char *name) const {
        if (!valid_name(name))
            return nullptr;
        const auto pos = position(name);
        if (pos == names.count)
            return nullptr;
        const T &row = rows[names[pos]];
        return equal(row.name, name) ? &row : nullptr;
    }

    bool reserve(usize count) { return rows.reserve(count) && names.reserve(count); }

    void append(const T &row) {
        names.insert(position(row.name), u32(rows.count));
        rows.insert(rows.count, row);
    }

    bool valid() const {
        if (!rows.count || names.count != rows.count)
            return false;
        u32 previous{};
        for (usize i = 0; i < rows.count; ++i) {
            const auto key = id(rows[i]);
            if (key <= previous || key == UINT32_MAX || !canonical(rows[i].name) ||
                names[i] >= rows.count)
                return false;
            previous = key;
        }
        // Strict ordering proves uniqueness and a complete permutation.
        for (usize i = 1; i < names.count; ++i)
            if (!before(rows[names[i - 1]].name, rows[names[i]].name))
                return false;
        return true;
    }
};

constexpr u64 pair(u32 uid, u32 gid) {
    return (u64(uid) << 32) | gid;
}

// Native little-endian v1. No bool, padding, object addresses or spare slots
// go on disk. The digest detects corruption. Storage supplies access control.
struct Header {
    char magic[8];
    u32 version, users, groups, reserved;
    u64 links;
};

struct StoredUser {
    u32 uid, gid, flags;
    char name[name_size];
};

constexpr char magic[] = "xCoreACC";
constexpr usize marker_size = sizeof(enrollment_marker) - 1;
constexpr usize digest_size = 32;
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);
static_assert(sizeof(Header) == 32 && sizeof(StoredUser) == 44 && sizeof(Group) == 36 &&
              sizeof(Verifier) == 64);

usize image_size(usize users, usize groups, usize links) {
    // The user and group counts fit u32. A sparse membership relation
    // can require more than 32 bits. Check before multiplying its length.
    const usize fixed = sizeof(Header) + digest_size +
                        users * (sizeof(StoredUser) + sizeof(Verifier) + sizeof(u32)) +
                        groups * (sizeof(Group) + sizeof(u32));
    return links > (SIZE_MAX - fixed) / sizeof(u64) ? 0 : fixed + links * sizeof(u64);
}
} // namespace

struct Accounts::Data {
    Directory<User> users;
    Directory<Group> groups;
    Array<Verifier, true> secrets;
    Array<u64> links;

    usize position(u32 uid, u32 gid) const {
        return links.lower([key = pair(uid, gid)](u64 value) { return value < key; });
    }

    usize index(const User *row) const { return row - users.rows.storage.get(); }

    bool active_admin(const User *except = nullptr) const {
        for (usize i = 0; i < users.rows.count; ++i) {
            const auto &row = users.rows[i];
            if (&row != except && row.administrator && !row.disabled)
                return true;
        }
        return false;
    }
};

void Accounts::release(Data *data) {
    data->~Data();
    free_bytes(data);
}

usize Accounts::user_count() const {
    return data_ ? data_->users.rows.count : 0;
}

usize Accounts::group_count() const {
    return data_ ? data_->groups.rows.count : 0;
}

const User *Accounts::user_at(usize index) const {
    return index < user_count() ? &data_->users.rows[index] : nullptr;
}

const Group *Accounts::group_at(usize index) const {
    return index < group_count() ? &data_->groups.rows[index] : nullptr;
}

const User *Accounts::user(u32 uid) const {
    return data_ ? data_->users.find(uid) : nullptr;
}

const Group *Accounts::group(u32 gid) const {
    return data_ ? data_->groups.find(gid) : nullptr;
}

const User *Accounts::user(const char *name) const {
    return data_ ? data_->users.find(name) : nullptr;
}

const Group *Accounts::group(const char *name) const {
    return data_ ? data_->groups.find(name) : nullptr;
}

bool Accounts::member(u32 uid, u32 gid) const {
    const auto *row = user(uid);
    if (!row)
        return false;
    if (row->gid == gid)
        return true;
    const auto index = data_->position(uid, gid);
    return index < data_->links.count && data_->links[index] == pair(uid, gid);
}

Result<usize> Accounts::supplementary(u32 uid, u32 *out, usize capacity) const {
    if (!user(uid))
        return std::unexpected(Status::missing);
    const auto first = data_->position(uid, 0);
    const auto count = data_->position(uid, UINT32_MAX) - first;
    if (!out && capacity)
        return std::unexpected(Status::invalid);
    if (!out)
        return count;
    if (capacity < count)
        return std::unexpected(Status::limit);
    for (usize i = 0; i < count; ++i)
        out[i] = u32(data_->links[first + i]);
    return count;
}

Result<u32> Accounts::insert(const char *name, Bytes password, bool administrator) {
    if (!valid_name(name) || !valid_password(password))
        return std::unexpected(Status::invalid);
    if (user(name) || group(name))
        return std::unexpected(Status::conflict);
    const u32 uid = data_->users.next(), gid = data_->groups.next();
    if (uid == UINT32_MAX || gid == UINT32_MAX)
        return std::unexpected(Status::limit);

    User entry{uid, gid, administrator, false, {}};
    Group primary{gid, {}};
    copy_string(entry.name, name_size, name);
    copy_string(primary.name, name_size, name);
    Verifier secret{};
    ScopeExit clear{[&] { wipe(&secret, sizeof(secret)); }};
    if (auto status = secret.assign(password); status != Status::ok)
        return std::unexpected(status);
    if (!data_->users.reserve(user_count() + 1) || !data_->groups.reserve(group_count() + 1) ||
        !data_->secrets.reserve(user_count() + 1))
        return std::unexpected(Status::no_memory);
    data_->secrets[data_->secrets.count++] = secret;
    data_->users.append(entry);
    data_->groups.append(primary);
    return uid;
}

Result<u32> Accounts::enroll(const char *name, Bytes password) {
    if (!provisioned())
        return std::unexpected(Status::unavailable);
    if (initialized())
        return std::unexpected(Status::conflict);
    return insert(name, password, true);
}

Result<u32> Accounts::create(const char *name, Bytes password, bool administrator) {
    if (!initialized())
        return std::unexpected(Status::unavailable);
    return insert(name, password, administrator);
}

Result<u32> Accounts::add_group(const char *name) {
    if (!initialized())
        return std::unexpected(Status::unavailable);
    if (!valid_name(name))
        return std::unexpected(Status::invalid);
    if (group(name))
        return std::unexpected(Status::conflict);
    const auto gid = data_->groups.next();
    if (gid == UINT32_MAX)
        return std::unexpected(Status::limit);
    Group entry{gid, {}};
    copy_string(entry.name, name_size, name);
    if (!data_->groups.reserve(group_count() + 1))
        return std::unexpected(Status::no_memory);
    data_->groups.append(entry);
    return gid;
}

Status Accounts::join(u32 uid, u32 gid) {
    const auto *row = user(uid);
    if (!row || !group(gid))
        return Status::missing;
    if (row->disabled)
        return Status::denied;
    const auto index = data_->position(uid, gid);
    auto &links = data_->links;
    if (row->gid == gid || (index < links.count && links[index] == pair(uid, gid)))
        return Status::conflict;
    if (!links.reserve(links.count + 1))
        return Status::no_memory;
    links.insert(index, pair(uid, gid));
    return Status::ok;
}

Status Accounts::disable(u32 uid) {
    const auto *row = user(uid);
    if (!row)
        return Status::missing;
    if (row->administrator && !data_->active_admin(row))
        return Status::denied;
    data_->users.rows[data_->index(row)].disabled = true;
    return Status::ok;
}

Status Accounts::rotate(u32 uid, Bytes old_secret, Bytes replacement) {
    const auto *row = user(uid);
    if (!row || row->disabled)
        return Status::denied;
    if (!valid_password(replacement))
        return Status::invalid;
    auto &verifier = data_->secrets[data_->index(row)];
    if (auto status = verifier.verify(old_secret); status != Status::ok)
        return status;
    return verifier.assign(replacement);
}

Result<u32> Accounts::authenticate(const char *name, Bytes password) const {
    if (!initialized())
        return std::unexpected(Status::unavailable);
    const auto *row = user(name);
    // Unknown and disabled names pay the same derivation as a known user.
    // No comparison result can authorize a missing or disabled account.
    const auto &verifier = data_->secrets[row ? data_->index(row) : 0];
    if (auto status = verifier.verify(password); status != Status::ok)
        return std::unexpected(status);
    if (!row || row->disabled)
        return std::unexpected(Status::denied);
    return row->uid;
}

Status Accounts::validate() const {
    if (!provisioned())
        return Status::unavailable;
    if (!initialized())
        return group_count() || data_->links.count || data_->secrets.count ? Status::bad_image
                                                                           : Status::ok;
    if (!data_->users.valid() || !data_->groups.valid() || data_->secrets.count != user_count() ||
        !data_->active_admin())
        return Status::bad_image;
    for (usize i = 0; i < user_count(); ++i) {
        const auto &row = *user_at(i);
        const auto *primary = group(row.gid);
        if (!primary || !equal(row.name, primary->name) || !data_->secrets[i].valid())
            return Status::bad_image;
    }
    for (usize i = 0; i < data_->links.count; ++i) {
        const auto key = data_->links[i];
        const auto *row = user(u32(key >> 32));
        if ((i && key <= data_->links[i - 1]) || !row || row->gid == u32(key) || !group(u32(key)))
            return Status::bad_image;
    }
    return Status::ok;
}

usize Accounts::encoded_size() const {
    if (!provisioned())
        return 0;
    return initialized() ? image_size(user_count(), group_count(), data_->links.count)
                         : marker_size;
}

Status Accounts::encode(void *destination, usize capacity) const {
    const auto size = encoded_size();
    if (!provisioned())
        return Status::unavailable;
    if (!destination)
        return Status::invalid;
    if (!size || capacity < size)
        return Status::limit;
    if (!initialized()) {
        memcpy(destination, enrollment_marker, marker_size);
        return Status::ok;
    }
    auto *base = static_cast<u8 *>(destination);
    auto *cursor = base;
    const auto write = [&](const void *source, usize bytes) {
        if (bytes)
            memcpy(cursor, source, bytes);
        cursor += bytes;
    };
    const auto array = [&](const auto &rows) {
        write(rows.storage.get(), rows.count * sizeof(rows[0]));
    };
    Header header{{}, 1, u32(user_count()), u32(group_count()), 0, data_->links.count};
    memcpy(header.magic, magic, sizeof(header.magic));
    write(&header, sizeof(header));
    for (usize i = 0; i < user_count(); ++i) {
        const auto &row = *user_at(i);
        StoredUser record{row.uid, row.gid, u32(row.administrator) | (u32(row.disabled) << 1), {}};
        memcpy(record.name, row.name, name_size);
        write(&record, sizeof(record));
    }
    array(data_->groups.rows);
    array(data_->secrets);
    array(data_->users.names);
    array(data_->groups.names);
    array(data_->links);
    crypto_blake2b(cursor, digest_size, base, size - digest_size);
    return Status::ok;
}

Status Accounts::decode(Bytes bytes) {
    if (!bytes.data)
        return Status::bad_image;
    const bool marker =
        bytes.size == marker_size && !memcmp(bytes.data, enrollment_marker, marker_size);
    Header header{};
    if (marker) {
        if (initialized())
            return Status::denied;
    } else {
        if (bytes.size < sizeof(header) + digest_size)
            return Status::bad_image;
        memcpy(&header, bytes.data, sizeof(header));
        if (memcmp(header.magic, magic, sizeof(header.magic)) || header.version != 1 ||
            header.reserved || !header.users || header.groups < header.users ||
            header.groups == UINT32_MAX || header.links > u64(header.users) * (header.groups - 1) ||
            image_size(header.users, header.groups, header.links) != bytes.size)
            return Status::bad_image;
        u8 digest[digest_size];
        crypto_blake2b(digest, digest_size, bytes.data, bytes.size - digest_size);
        if (crypto_verify32(digest, bytes.data + bytes.size - digest_size))
            return Status::bad_image;
    }

    Accounts candidate;
    auto *storage = allocate_bytes(sizeof(Data));
    if (!storage)
        return Status::no_memory;
    candidate.data_.reset(::new (storage) Data{});
    auto &data = *candidate.data_;
    if (!data.users.reserve(header.users) || !data.groups.reserve(header.groups) ||
        !data.secrets.reserve(header.users) || !data.links.reserve(header.links))
        return Status::no_memory;

    auto *cursor = bytes.data + (marker ? marker_size : sizeof(header));
    const auto array = [&](auto &rows, usize count) {
        const auto size = count * sizeof(rows[0]);
        if (size)
            memcpy(rows.storage.get(), cursor, size);
        cursor += size;
        rows.count = count;
    };
    for (usize i = 0; i < header.users; ++i) {
        StoredUser record;
        memcpy(&record, cursor, sizeof(record));
        cursor += sizeof(record);
        if (record.flags & ~u32{3})
            return Status::bad_image;
        auto &row = data.users.rows[i];
        row = {record.uid, record.gid, bool(record.flags & 1), bool(record.flags & 2), {}};
        memcpy(row.name, record.name, name_size);
    }
    data.users.rows.count = header.users;
    array(data.groups.rows, header.groups);
    array(data.secrets, header.users);
    array(data.users.names, header.users);
    array(data.groups.names, header.groups);
    array(data.links, header.links);
    if (const auto status = candidate.validate(); status != Status::ok)
        return status;
    data_.reset(candidate.data_.release());
    return Status::ok;
}
} // namespace services::identity
