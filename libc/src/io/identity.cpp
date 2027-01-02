#include "../error.hpp"
#include "client/credentials.hpp"
#include "protocol/identity.hpp"
#include <xc/events.hpp>
#include <xc/heap.hpp>
#include <xc/text.hpp>
#include <grp.h>
#include <new>
#include <pwd.h>
#include <unistd.h>

namespace {
using namespace xc;
using services::service;
using services::Slot;
using services::identity::Credentials;
using services::identity::Lookup;
using services::identity::name_size;
using services::identity::Projection;
using services::identity::valid_name;

// The process retains one read-only mapping across fork. Never cache a
// subject or a credential, since assignment and revocation can change.
Result<Credentials> current() {
    const auto handle = service(Slot::sessions);
    if (!handle)
        return Credentials{};
    const auto subject = current_subject();
    if (!subject)
        return std::unexpected(subject.error());
    if (!*subject)
        return std::unexpected(Status::denied);

    static constinit u64 address{}, extent{};
    auto base = __atomic_load_n(&address, __ATOMIC_ACQUIRE);
    if (!base) {
        auto view = Mapping::map(handle);
        if (!view)
            return std::unexpected(view.error());
        if (!Projection{view->data(), view->size()})
            return std::unexpected(Status::bad_image);
        // All racing views name the same fixed-size startup object.
        __atomic_store_n(&extent, view->size(), __ATOMIC_RELAXED);
        if (__atomic_compare_exchange_n(&address, &base, view->address(), false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE))
            base = view->release();
    }
    return Projection{reinterpret_cast<u8 *>(base), __atomic_load_n(&extent, __ATOMIC_RELAXED)}
        .lookup(*subject);
}

int error_code(Status rc) {
    if (rc == Status::bad_image)
        return EIO;
    if (rc == Status::conflict)
        return EAGAIN;
    return libc::error(rc);
}

u32 current_id(bool user) {
    const auto credentials = current();
    if (!credentials) {
        errno = error_code(credentials.error());
        return services::identity::anonymous;
    }
    return user ? credentials->uid : credentials->gid;
}

struct Key {
    Lookup op;
    u32 id{};
    const char *name{};
};

struct Entry {
    u32 id{}, gid{};
    char name[name_size]{};
};

Result<Message> query(const Message &call) {
    const auto port = service(Slot::identity);
    if (!port)
        return std::unexpected(Status::denied);
    const auto result = request(port, call);
    if (result.status != Status::ok)
        return std::unexpected(result.status);
    return result.message;
}

bool valid_id(u64 id) {
    return id && id < services::identity::anonymous;
}

Result<Entry> lookup(const Key &key) {
    auto call = services::message(key.op);
    const bool named = key.op == Lookup::user_name || key.op == Lookup::group_name;
    if (named) {
        if (!key.name)
            return std::unexpected(Status::invalid);
        if (!valid_name(key.name))
            return std::unexpected(Status::missing);
        call.length = length(key.name);
        memcpy(call.text, key.name, call.length);
    } else {
        call.args[0] = key.id;
    }
    const auto reply = query(call);
    if (!reply)
        return std::unexpected(reply.error());
    const bool user =
        key.op == Lookup::user_id || key.op == Lookup::user_name || key.op == Lookup::user_at;
    if (!reply->length || reply->length >= name_size || !valid_id(reply->args[0]) ||
        (user && !valid_id(reply->args[1])))
        return std::unexpected(Status::bad_image);
    Entry row{u32(reply->args[0]), u32(reply->args[1])};
    memcpy(row.name, reply->text, reply->length);
    if (!valid_name(row.name) || length(row.name) != reply->length ||
        (named && !equal(key.name, row.name)) ||
        ((key.op == Lookup::user_id || key.op == Lookup::group_id) && key.id != row.id))
        return std::unexpected(Status::bad_image);
    return row;
}

constexpr char home[] = "/home/";
constexpr char fields[] = "*\0/boot/shell";
constexpr usize prefix = sizeof(home) - 1;
constexpr usize user_bytes = 2 * name_size + prefix + sizeof(fields);

int user_record(Key key, passwd *out, char *buffer, usize size, passwd **result) {
    if (!result)
        return EINVAL;
    *result = nullptr;
    if (!out || (!buffer && size))
        return EINVAL;
    const auto row = lookup(key);
    if (!row)
        return row.error() == Status::missing ? 0 : error_code(row.error());
    const usize n = length(row->name) + 1;
    if (!buffer || size < 2 * n + prefix + sizeof(fields))
        return ERANGE;

    auto *dir = buffer + n;
    auto *marker = dir + prefix + n;
    memcpy(buffer, row->name, n);
    memcpy(dir, home, prefix);
    memcpy(dir + prefix, row->name, n);
    memcpy(marker, fields, sizeof(fields));
    // The public fields carry only a locked marker and an empty GECOS.
    *out = {buffer, marker, row->id, row->gid, marker + 1, dir, marker + 2};
    *result = out;
    return 0;
}

passwd *user_result(Key key) {
    static constinit thread_local char text[user_bytes];
    static constinit thread_local passwd entry{};
    passwd *found;
    if (const int rc = user_record(key, &entry, text, sizeof(text), &found))
        errno = rc;
    return found;
}

// Reentrant calls borrow a fixed buffer. The thread-local variant
// retains its allocation across lookups and releases it at thread exit.
class GroupBuffer {
    usize capacity_{};
    bool owned_{true};

  public:
    char *data{};

    constexpr GroupBuffer() = default;

    GroupBuffer(char *storage, usize size) : capacity_(size), owned_(false), data(storage) {}

    GroupBuffer(const GroupBuffer &) = delete;
    GroupBuffer &operator=(const GroupBuffer &) = delete;

    ~GroupBuffer() {
        if (owned_)
            free_bytes(data);
    }

    bool valid() const { return data || !capacity_; }

    int reserve(usize bytes) {
        if (bytes <= capacity_)
            return 0;
        if (!owned_)
            return ERANGE;
        const auto size = max(bytes, 2 * capacity_);
        auto *next = static_cast<char *>(resize_bytes(data, size));
        if (!next)
            return ENOMEM;
        data = next;
        capacity_ = size;
        return 0;
    }
};

int members(u32 gid, GroupBuffer &storage, usize first, char **&list) {
    // Keep offsets until the final page so that growing a buffer cannot
    // invalidate member pointers. A changed database fails the whole call.
    u64 cursor{}, version{};
    usize used = first, count{};
    do {
        auto call = services::message(Lookup::members);
        call.args[0] = gid;
        call.args[1] = cursor;
        call.args[2] = version;
        const auto page = query(call);
        if (!page)
            return error_code(page.error());
        const auto next = page->args[0];
        if (page->length > sizeof(page->text) || !page->args[1] ||
            (version && version != page->args[1]) ||
            (next && (next <= cursor || next >= UINT32_MAX)))
            return EIO;
        version = page->args[1];
        cursor = next;
        for (usize i = 0; i < page->length; ++i) {
            const auto *name = page->text + i;
            while (i < page->length && page->text[i])
                ++i;
            if (i == page->length || !valid_name(name))
                return EIO;
            ++count;
        }
        if (const auto rc = storage.reserve(used + page->length))
            return rc;
        memcpy(storage.data + used, page->text, page->length);
        used += page->length;
    } while (cursor);

    const auto base = reinterpret_cast<usize>(storage.data);
    const auto offset = align_up(base + used, alignof(char *)) - base;
    if (const auto rc = storage.reserve(offset + (count + 1) * sizeof(char *)))
        return rc;
    list = ::new (storage.data + offset) char *[count + 1];
    auto *p = storage.data + first;
    for (usize i = 0; i < count; ++i) {
        list[i] = p;
        p += length(p) + 1;
    }
    list[count] = nullptr;
    return 0;
}

int group_record(Key key, group *out, GroupBuffer &storage, group **result) {
    if (!result)
        return EINVAL;
    *result = nullptr;
    if (!out || !storage.valid())
        return EINVAL;
    const auto row = lookup(key);
    if (!row)
        return row.error() == Status::missing ? 0 : error_code(row.error());
    const auto n = length(row->name) + 1;
    if (const auto rc = storage.reserve(n + 2))
        return rc;
    char **list;
    if (const auto rc = members(row->id, storage, n + 2, list))
        return rc;
    memcpy(storage.data, row->name, n);
    memcpy(storage.data + n, "*", 2);
    *out = {storage.data, storage.data + n, row->id, list};
    *result = out;
    return 0;
}

group *group_result(Key key) {
    static thread_local GroupBuffer storage;
    static constinit thread_local group entry{};
    group *found;
    if (const auto rc = group_record(key, &entry, storage, &found))
        errno = rc;
    return found;
}

constinit thread_local u32 user_index{}, group_index{};
} // namespace

extern "C" {
uid_t getuid() {
    return current_id(true);
}

uid_t geteuid() {
    return current_id(true);
}

gid_t getgid() {
    return current_id(false);
}

gid_t getegid() {
    return current_id(false);
}

int getgroups(int size, gid_t groups[]) {
    if (size < 0)
        return libc::fail(EINVAL);
    const auto credentials = current();
    if (!credentials)
        return libc::fail(error_code(credentials.error()));
    if (credentials->count > INT32_MAX)
        return libc::fail(EOVERFLOW);
    const auto count = int(credentials->count);
    if (!size || !count)
        return count;
    if (size < count)
        return libc::fail(EINVAL);
    if (!groups)
        return libc::fail(EFAULT);
    memcpy(groups, credentials->groups, count * sizeof(gid_t));
    return count;
}

int getpwuid_r(uid_t uid, passwd *out, char *buffer, size_t size, passwd **result) {
    return user_record({Lookup::user_id, uid}, out, buffer, size, result);
}

int getpwnam_r(const char *name, passwd *out, char *buffer, size_t size, passwd **result) {
    return user_record({Lookup::user_name, 0, name}, out, buffer, size, result);
}

passwd *getpwuid(uid_t uid) {
    return user_result({Lookup::user_id, uid});
}

passwd *getpwnam(const char *name) {
    return user_result({Lookup::user_name, 0, name});
}

void setpwent() {
    user_index = 0;
}

void endpwent() {
    user_index = 0;
}

passwd *getpwent() {
    auto *entry = user_result({Lookup::user_at, user_index});
    if (entry)
        ++user_index;
    return entry;
}

int getgrgid_r(gid_t gid, group *out, char *buffer, size_t size, group **result) {
    GroupBuffer storage{buffer, size};
    return group_record({Lookup::group_id, gid}, out, storage, result);
}

int getgrnam_r(const char *name, group *out, char *buffer, size_t size, group **result) {
    GroupBuffer storage{buffer, size};
    return group_record({Lookup::group_name, 0, name}, out, storage, result);
}

group *getgrgid(gid_t gid) {
    return group_result({Lookup::group_id, gid});
}

group *getgrnam(const char *name) {
    return group_result({Lookup::group_name, 0, name});
}

void setgrent() {
    group_index = 0;
}

void endgrent() {
    group_index = 0;
}

group *getgrent() {
    auto *entry = group_result({Lookup::group_at, group_index});
    if (entry)
        ++group_index;
    return entry;
}
}
