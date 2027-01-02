#pragma once
#include "credentials.hpp"
#include <xc/memory.hpp>
#include <xc/result.hpp>

namespace services::identity {
// A boot owns the projection. One issuer appends records in reservation
// order. Clients borrow group arrays directly from the read-only mapping.
// Revocation closes future admissions and never reuses directly read bytes.
class Projection {
    struct Header {
        u32 published;
        u32 failures;
        u64 retry_ns;
        u64 directory_version;
        u64 console;
    };

    struct Record {
        Subject subject;
        u32 uid, gid, offset, count;
        u32 administrator, active;
        char name[name_size];
    };

    static_assert(sizeof(Record) == 64);

    u8 *base_{};
    usize bytes_{};

    Header &header() const { return *reinterpret_cast<Header *>(base_); }

    Record &at(usize index) const {
        return *reinterpret_cast<Record *>(base_ + sizeof(Header) + index * sizeof(Record));
    }

    usize size() const { return __atomic_load_n(&header().published, __ATOMIC_ACQUIRE); }

    bool fits(usize n) const { return n <= (bytes_ - sizeof(Header)) / sizeof(Record); }

    Record *find(Subject wanted) const {
        if (!wanted || !*this)
            return nullptr;
        const auto n = size();
        if (!fits(n))
            return nullptr;
        usize lo = 0, hi = n;
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (at(mid).subject.revision < wanted.revision)
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo < n && at(lo).subject == wanted ? &at(lo) : nullptr;
    }

  public:
    Projection() = default;

    Projection(u8 *address, usize bytes) : base_(address), bytes_(bytes) {}

    explicit operator bool() const {
        return base_ && reinterpret_cast<uintptr_t>(base_) % alignof(Header) == 0 &&
               bytes_ >= sizeof(Header) && bytes_ <= UINT32_MAX && bytes_ % sizeof(u32) == 0;
    }

    Result<Credentials> lookup(Subject subject) const {
        const auto *record = find(subject);
        if (!record || !__atomic_load_n(&record->active, __ATOMIC_ACQUIRE))
            return std::unexpected(Status::denied);
        if (record->offset > bytes_ || record->offset % sizeof(u32) ||
            record->count > (bytes_ - record->offset) / sizeof(u32) || !record->uid ||
            !record->gid || !valid_name(record->name))
            return std::unexpected(Status::bad_image);
        return Credentials{subject,       record->uid,
                           record->gid,   reinterpret_cast<const u32 *>(base_ + record->offset),
                           record->count, bool(record->administrator),
                           record->name};
    }

    // Below this point operations require the issuer's writable grant.
    // Grow record headers forwards and variable group arrays backwards.
    // Only the release store commits space, even across service failure.
    Status publish(const Credentials &entry) {
        if (!*this || !entry.subject || !entry.uid || !entry.gid || entry.uid == anonymous ||
            entry.gid == anonymous || !valid_name(entry.name) || (!entry.groups && entry.count))
            return Status::invalid;
        const auto n = size();
        if (!fits(n + 1))
            return Status::limit;
        if (n && entry.subject.revision <= at(n - 1).subject.revision)
            return Status::conflict;
        const auto top = n ? at(n - 1).offset : bytes_;
        const auto start = sizeof(Header) + (n + 1) * sizeof(Record);
        if (top > bytes_ || top % sizeof(u32))
            return Status::bad_image;
        if (top < start || entry.count > (top - start) / sizeof(u32))
            return Status::limit;
        const auto bytes = entry.count * sizeof(u32);
        const auto offset = top - bytes;
        for (usize i = 0; i < entry.count; ++i)
            if (!entry.groups[i] || entry.groups[i] == anonymous ||
                (i && entry.groups[i - 1] >= entry.groups[i]))
                return Status::invalid;
        if (bytes)
            memcpy(base_ + offset, entry.groups, bytes);
        auto &r = at(n);
        r = {entry.subject,    entry.uid,           entry.gid, u32(offset),
             u32(entry.count), entry.administrator, 1,         {}};
        for (usize i = 0; entry.name[i]; ++i)
            r.name[i] = entry.name[i];
        __atomic_store_n(&header().published, u32(n + 1), __ATOMIC_RELEASE);
        return Status::ok;
    }

    // A lookup continuation cannot cross an edit or owner replacement.
    Result<u64> change_directory() {
        auto &value = header().directory_version;
        if (value == UINT64_MAX)
            return std::unexpected(Status::limit);
        return ++value;
    }

    // The issuer has one control endpoint for the local UART. Only it
    // owns the lease watch. Readers authorize against immutable records.
    Subject console() const { return Subject{header().console}; }

    void track_console(Subject subject) {
        if (const auto prior = console(); prior && prior != subject)
            revoke(prior);
        header().console = subject.revision;
    }

    void revoke(Subject subject) {
        if (auto *record = find(subject))
            __atomic_store_n(&record->active, 0, __ATOMIC_RELEASE);
        if (subject && subject == console())
            header().console = 0;
    }

    void revoke_user(u32 uid) {
        const auto n = size();
        if (fits(n))
            for (usize i = 0; i < n; ++i)
                if (at(i).uid == uid)
                    __atomic_store_n(&at(i).active, 0, __ATOMIC_RELEASE);
    }

    // One trusted serial console. The backoff outlives a replacement issuer.
    bool throttled(u64 now) const { return now < header().retry_ns; }

    void failed(u64 now) {
        auto &h = header();
        constexpr u64 second = 1'000'000'000;
        const auto wait = second << min(h.failures, 5);
        if (h.failures < 5)
            ++h.failures;
        h.retry_ns = now + min(UINT64_MAX - now, wait);
    }

    void succeeded() {
        header().failures = 0;
        header().retry_ns = 0;
    }
};
} // namespace services::identity
