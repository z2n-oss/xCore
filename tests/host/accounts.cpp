#include "services/identity/accounts.hpp"
#include <xc/heap.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <monocypher.h>
#include <stdexcept>
#include <vector>

namespace {
using namespace services::identity;
using Image = std::vector<u8>;

int budget = -1;
usize live{};

void require(bool ok, const char *what) {
    if (!ok)
        throw std::runtime_error(what);
}

Bytes view(const Image &image) {
    return {image.data(), image.size()};
}

Image encode(const Accounts &db) {
    Image result(db.encoded_size());
    require(db.encode(result.data(), result.size()) == Status::ok, "encode");
    return result;
}

void field(Image &image, usize offset, u32 value) {
    memcpy(image.data() + offset, &value, sizeof(value));
    crypto_blake2b(image.data() + image.size() - 32, 32, image.data(), image.size() - 32);
}

// A minimal v1 snapshot contains one user and one group. Recompute the
// checksum to test record validation separately from corruption detection.
void encoding(Accounts &db, Bytes secret) {
    auto bytes = encode(db);
    require(bytes.size() == 216 && std::search(bytes.begin(), bytes.end(), secret.data,
                                               secret.data + secret.size) == bytes.end(),
            "unexpected stored data");
    const Image saved = bytes;
    require(db.encode(bytes.data(), bytes.size() - 1) == Status::limit && bytes == saved,
            "short output");
    bytes[100] ^= 1;
    require(db.decode(view(bytes)) == Status::bad_image, "checksum");
    for (usize n = 0; n < saved.size(); ++n)
        require(db.decode({saved.data(), n}) == Status::bad_image, "truncated image");
    for (auto offset : {8, 12, 16, 24, 32, 36, 40, 44, 76, 112, 116, 120, 124, 176, 180}) {
        bytes = saved;
        field(bytes, offset, UINT32_MAX);
        require(db.decode(view(bytes)) == Status::bad_image && encode(db) == saved,
                "invalid v1 record or lost active state");
    }
    bytes = saved;
    field(bytes, 40, 0);
    require(db.decode(view(bytes)) == Status::bad_image, "no administrator");

    constexpr u32 sparse = UINT32_MAX - 1;
    bytes = saved;
    field(bytes, 32, sparse);
    field(bytes, 36, sparse);
    field(bytes, 76, sparse);
    bytes.insert(bytes.begin(), 0);
    Accounts loaded;
    require(loaded.decode({bytes.data() + 1, bytes.size() - 1}) == Status::ok &&
                loaded.user_count() == 1 && loaded.user(sparse) && loaded.group(sparse) &&
                loaded.member(sparse, sparse) &&
                loaded.create("u", secret) == std::unexpected(Status::limit) &&
                loaded.add_group("g") == std::unexpected(Status::limit),
            "sparse IDs or wraparound");
}

void membership(Accounts &db, u32 uid) {
    const auto primary = db.user(uid)->gid;
    require(db.member(uid, primary) && db.join(uid, primary) == Status::conflict &&
                db.join(0, primary) == Status::missing && db.join(uid, 0) == Status::missing,
            "primary membership");
    constexpr u32 count = 257;
    u32 ids[count]{};
    for (u32 i = 0; i < count; ++i) {
        char name[32];
        std::snprintf(name, sizeof(name), "staff.%u", count - i);
        const auto gid = db.add_group(name);
        require(gid && db.group(name) == db.group(*gid) && db.group(*gid), "group lookup");
        ids[i] = *gid;
    }
    for (u32 i = count; i; --i)
        require(db.join(uid, ids[i - 1]) == Status::ok, "join");
    u32 groups[count]{};
    require(db.join(uid, ids[0]) == Status::conflict &&
                db.supplementary(uid, nullptr, 0) == count &&
                db.supplementary(uid, groups, count - 1) == std::unexpected(Status::limit) &&
                !groups[0] && db.supplementary(uid, groups, count) == count &&
                std::equal(std::begin(ids), std::end(ids), groups),
            "supplementary order or partial result");
}

void lifecycle(Bytes first, Bytes second) {
    const Bytes marker{reinterpret_cast<const u8 *>(enrollment_marker),
                       sizeof(enrollment_marker) - 1};
    Accounts db;
    require(db.decode({}) == Status::bad_image &&
                db.decode({marker.data, marker.size + 1}) == Status::bad_image &&
                db.enroll("owner", first) == std::unexpected(Status::unavailable) &&
                db.decode(marker) == Status::ok && db.provisioned() && !db.initialized() &&
                db.create("owner", first) == std::unexpected(Status::unavailable),
            "explicit provisioning");
    const auto admin = db.enroll("owner", first);
    require(admin && *admin && db.user(*admin)->administrator &&
                db.disable(*admin) == Status::denied &&
                db.enroll("other", second) == std::unexpected(Status::conflict) &&
                db.decode(marker) == Status::denied && db.validate() == Status::ok,
            "first administrator");
    encoding(db, first);

    const auto ordinary = db.create("Editor_7", first);
    require(ordinary && db.user(*ordinary) == db.user("Editor_7") &&
                !db.user(*ordinary)->administrator && db.user_at(1) == db.user(*ordinary) &&
                !db.user_at(2) && !db.group_at(2) &&
                db.create("owner", second) == std::unexpected(Status::conflict) &&
                db.add_group("Editor_7") == std::unexpected(Status::conflict),
            "user lookup or duplicate");
    membership(db, *ordinary);
    const auto snapshot = encode(db);
    auto broken = snapshot;
    // The low word of the final v1 membership names its group.
    field(broken, broken.size() - 32 - 8, db.user(*ordinary)->gid);
    require(db.decode(view(broken)) == Status::bad_image && encode(db) == snapshot,
            "primary group repeated as supplementary");
    require(db.authenticate("missing", first) == std::unexpected(Status::denied) &&
                db.authenticate("owner", second) == std::unexpected(Status::denied) &&
                db.rotate(*ordinary, second, first) == Status::denied,
            "incorrect credentials");

    budget = 1;
    require(db.rotate(*ordinary, first, second) == Status::no_memory && encode(db) == snapshot,
            "failed rotation changed state");
    budget = -1;
    require(db.rotate(*ordinary, first, second) == Status::ok &&
                db.authenticate("Editor_7", second) == ordinary &&
                db.authenticate("Editor_7", first) == std::unexpected(Status::denied) &&
                db.authenticate("owner", first) == admin,
            "rotation");
    require(db.disable(*ordinary) == Status::ok && db.user(*ordinary)->disabled &&
                db.authenticate("Editor_7", second) == std::unexpected(Status::denied) &&
                db.rotate(*ordinary, second, first) == Status::denied,
            "disabled account");
    const auto image = encode(db);
    Accounts restored;
    require(restored.decode(marker) == Status::ok, "marker");
    for (int i = 0;; ++i) {
        budget = i;
        const auto status = restored.decode(view(image));
        if (status == Status::ok)
            break;
        require(status == Status::no_memory && !budget && !restored.initialized() &&
                    restored.validate() == Status::ok,
                "failed import changed state");
    }
    budget = -1;
    require(encode(restored) == image && restored.user(*ordinary)->disabled &&
                restored.authenticate("owner", first) == admin,
            "recovery");
    const auto replacement = restored.create("backup", second, true);
    require(replacement && *replacement > *ordinary && restored.disable(*admin) == Status::ok &&
                restored.disable(*replacement) == Status::denied &&
                restored.validate() == Status::ok,
            "administrator replacement or ID reuse");
}

void run() {
    require(valid_name("_x.A-2") && !valid_name("") && !valid_name("4th") && !valid_name("a/b") &&
                !valid_name("a:bad") && !valid_name("abcdefghijklmnopqrstuvwxyz123456"),
            "name validation");
    u8 bytes[password_max + 1];
    for (usize i = 0; i < sizeof(bytes); ++i)
        bytes[i] = u8(' ' + i % 95);
    const Bytes first{bytes, password_min}, second{bytes, password_max};
    require(valid_password(first) && valid_password(second) &&
                !valid_password({bytes, password_min - 1}) &&
                !valid_password({bytes, sizeof(bytes)}),
            "password length");
    bytes[1] = 0;
    require(!valid_password(first), "embedded null");
    bytes[1] = '!';
    lifecycle(first, second);
    wipe(bytes, sizeof(bytes));
    require(std::all_of(std::begin(bytes), std::end(bytes), [](u8 value) { return !value; }),
            "secret buffer cleanup");
}
} // namespace

void *xc::allocate_bytes(usize size, usize alignment) {
    if (!budget || alignment > alignof(max_align_t))
        return nullptr;
    if (budget > 0)
        --budget;
    auto *result = std::malloc(size);
    live += result != nullptr;
    return result;
}

void xc::free_bytes(void *storage) {
    live -= storage != nullptr;
    std::free(storage);
}

int main() {
    run();
    require(!live, "account allocations");
    std::puts("accounts PASS");
}
