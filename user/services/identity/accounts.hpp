#pragma once
#include "password.hpp"
#include "protocol/credentials.hpp"
#include <xc/ownership.hpp>

namespace services::identity {
inline constexpr char enrollment_marker[] = "xCore-enroll-v1\n";

struct User {
    u32 uid, gid;
    bool administrator, disabled;
    char name[name_size];
};

struct Group {
    u32 gid;
    char name[name_size];
};

// The identity service owns one snapshot and authorizes every operation.
// Results borrow the snapshot until its next attempted edit. Secret inputs are
// caller-owned and must be wiped by the caller after use.
class Accounts {
    struct Data;
    static void release(Data *data);
    UniqueResource<Data *, release> data_;

    Result<u32> insert(const char *name, Bytes password, bool administrator);

  public:
    bool provisioned() const { return bool(data_); }

    bool initialized() const { return user_count() != 0; }

    // Only a provisioned enrollment marker permits the first account.
    // Decode validates a candidate before replacing the current snapshot.
    Status decode(Bytes bytes);
    usize encoded_size() const;
    Status encode(void *destination, usize capacity) const;
    Status validate() const;

    usize user_count() const;
    usize group_count() const;
    const User *user_at(usize index) const;
    const Group *group_at(usize index) const;
    const User *user(u32 uid) const;
    const Group *group(u32 gid) const;
    const User *user(const char *name) const;
    const Group *group(const char *name) const;
    bool member(u32 uid, u32 gid) const;
    // A null output and zero capacity query the count, excluding the primary group.
    Result<usize> supplementary(u32 uid, u32 *out, usize capacity) const;

    Result<u32> enroll(const char *name, Bytes password);
    Result<u32> create(const char *name, Bytes password, bool administrator = false);
    Result<u32> add_group(const char *name);
    Status join(u32 uid, u32 gid);
    Status disable(u32 uid);
    Status rotate(u32 uid, Bytes old_secret, Bytes replacement);
    Result<u32> authenticate(const char *name, Bytes password) const;
};
} // namespace services::identity
