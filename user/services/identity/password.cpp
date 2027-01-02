#include "password.hpp"
#include <xc/heap.hpp>
#include <xc/memory.hpp>
#include <xc/ownership.hpp>
#include <cpuid.h>
#include <monocypher.h>

namespace services::identity {
void wipe(void *data, usize bytes) noexcept {
    if (bytes)
        crypto_wipe(data, bytes);
}

bool valid_password(Bytes secret) noexcept {
    if (!secret.data || secret.size < password_min || secret.size > password_max)
        return false;
    for (usize i = 0; i < secret.size; ++i)
        if (secret.data[i] < 0x20 || secret.data[i] > 0x7e)
            return false;
    return true;
}

namespace {
bool random_word(u64 &word, bool seed) {
    for (unsigned attempt = 0; attempt < 10; ++attempt) {
        bool ready;
        if (seed)
            asm volatile("rdseed %0" : "=r"(word), "=@ccc"(ready));
        else
            asm volatile("rdrand %0" : "=r"(word), "=@ccc"(ready));
        if (ready)
            return true;
        __builtin_ia32_pause();
    }
    return false;
}

bool random_salt(u8 (&salt)[16]) {
    unsigned a, b, c, d;
    const bool seed = __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & bit_RDSEED);
    const bool random = __get_cpuid(1, &a, &b, &c, &d) && (c & bit_RDRND);
    for (usize i = 0; i < sizeof(salt); i += sizeof(u64)) {
        u64 word;
        if (!(seed && random_word(word, true)) && !(random && random_word(word, false)))
            return false;
        memcpy(salt + i, &word, sizeof(word));
    }
    return true;
}

// Scheme 1 is Argon2id v1.3, no key or associated data. The OWASP 19 MiB
// profile fits the 256 MiB guest. Never accept arbitrary costs from disk.
constexpr u32 argon2id_v13 = 1;
constexpr crypto_argon2_config profile{CRYPTO_ARGON2_ID, 19 * 1024, 2, 1};

Status derive(u8 (&tag)[32], const u8 (&salt)[16], Bytes secret) {
    // Monocypher wipes the entire work area before returning.
    UniqueResource<void *, free_bytes> work{allocate_bytes(usize(profile.nb_blocks) * 1024)};
    if (!work)
        return Status::no_memory;
    const crypto_argon2_inputs input{secret.data, salt, u32(secret.size), sizeof(salt)};
    crypto_argon2(tag, sizeof(tag), work.get(), profile, input, crypto_argon2_no_extras);
    return Status::ok;
}
} // namespace

bool detail::Verifier::valid() const {
    return scheme == argon2id_v13 && blocks == profile.nb_blocks && passes == profile.nb_passes &&
           lanes == profile.nb_lanes;
}

Status detail::Verifier::assign(Bytes secret) {
    if (!valid_password(secret))
        return Status::invalid;
    Verifier next{argon2id_v13, profile.nb_blocks, profile.nb_passes, profile.nb_lanes, {}, {}};
    ScopeExit clear{[&] { wipe(&next, sizeof(next)); }};
    if (!random_salt(next.salt))
        return Status::unavailable;
    const auto status = derive(next.tag, next.salt, secret);
    if (status == Status::ok)
        *this = next;
    return status;
}

Status detail::Verifier::verify(Bytes secret) const {
    if (!valid())
        return Status::bad_image;
    if (!valid_password(secret))
        return Status::denied;
    u8 candidate[sizeof(tag)]{};
    ScopeExit clear{[&] { wipe(candidate, sizeof(candidate)); }};
    if (auto status = derive(candidate, salt, secret); status != Status::ok)
        return status;
    return crypto_verify32(tag, candidate) == 0 ? Status::ok : Status::denied;
}
} // namespace services::identity
