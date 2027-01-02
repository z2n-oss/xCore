#include "catalog.hpp"
#include "protocol/files.hpp"
#include <bit>
#include <new>

namespace services::fat32 {
struct Catalog::Header {
    static constexpr u64 signature = 0x58434f50454e0001; // XCOPEN v1
    u64 magic, serial;
    u32 volume, cluster;
};

struct Catalog::Page {
    struct Index {
        fs::Links resident;
        u64 previous, next, occupied;
    } index;

    static constexpr usize count = (page_size - sizeof(Index)) / sizeof(OpenRecord);
    static_assert(count && count <= 64);
    OpenRecord rows[count];

    bool full() const { return index.occupied == low_bits(count); }
};

Catalog::Header &Catalog::header() const {
    return *reinterpret_cast<Header *>(memory_.base);
}

Catalog::Page &Catalog::page(u64 at) const {
    return *reinterpret_cast<Page *>(memory_.base + at);
}

u64 Catalog::offset(const void *item) const {
    return static_cast<const u8 *>(item) - memory_.base;
}

auto Catalog::pages() {
    static_assert(sizeof(Page) <= page_size);
    return fs::Ordered<Page, nullptr>(memory_.base, resident_, offsetof(Page, index.resident));
}

void Catalog::admit(Page &p) {
    if (partial_)
        page(partial_).index.previous = offset(&p);
    p.index.previous = 0;
    p.index.next = partial_;
    partial_ = offset(&p);
}

void Catalog::unlink(Page &p) {
    auto &index = p.index;
    if (index.previous)
        page(index.previous).index.next = index.next;
    else
        partial_ = index.next;
    if (index.next)
        page(index.next).index.previous = index.previous;
}

Status Catalog::recover(Page &p) {
    p.index = {};
    for (auto &row : p.rows) {
        const auto state = __atomic_load_n(&row.state, __ATOMIC_ACQUIRE);
        if (!state)
            continue;
        if (!row.id || row.id > header().serial || state > OpenRecord::interrupted ||
            !objects().insert(row))
            return Status::invalid;
        row.references = 0;
        p.index.occupied |= u64{1} << (&row - p.rows);
        if (state == OpenRecord::grant) {
            if (!row.lease.object || !row.lease.rights || (row.lease.rights & ~fs::access_mask))
                return Status::invalid;
        } else if (state == OpenRecord::linked || state == OpenRecord::detached) {
            // Never carry a traversal hint across owner replacement.
            row.point = {};
            if (row.where.parent < 2 ||
                (state == OpenRecord::detached) != (row.where.parent == private_cluster()) ||
                !locations().insert(row))
                return Status::invalid;
        }
    }
    if (!p.index.occupied) {
        (void)memory_.discard(offset(&p));
        return Status::ok;
    }
    if (!pages().insert(p))
        return Status::invalid;
    if (!p.full())
        admit(p);
    return Status::ok;
}

Status Catalog::attach(u32 volume) {
    if (!memory_.base || u64(memory_.base) % page_size || memory_.bytes % page_size ||
        memory_.bytes < page_size * 2 || memory_.bytes > UINT64_MAX - u64(memory_.base))
        return Status::invalid;
    auto first = memory_.next(0);
    if (!first) {
        if (first.error() != Status::missing)
            return first.error();
        if (const auto rc = memory_.populate(0); rc != Status::ok)
            return rc;
    } else if (*first)
        return Status::invalid;
    auto &meta = header();
    const auto magic = __atomic_load_n(&meta.magic, __ATOMIC_ACQUIRE);
    if (!magic) {
        const auto other = memory_.next(page_size);
        if (other || other.error() != Status::missing)
            return other ? Status::invalid : other.error();
        meta.volume = volume;
        meta.cluster = 0;
        meta.serial = 0;
        __atomic_store_n(&meta.magic, Header::signature, __ATOMIC_RELEASE);
        return Status::ok;
    }
    if (magic != Header::signature || volume != meta.volume)
        return Status::invalid;
    for (u64 at = page_size; at < memory_.bytes;) {
        const auto next = memory_.next(at);
        if (!next) {
            if (next.error() != Status::missing)
                return next.error();
            break;
        }
        if (*next < at || *next >= memory_.bytes || *next % page_size)
            return Status::invalid;
        if (const auto rc = recover(page(*next)); rc != Status::ok)
            return rc;
        at = *next + page_size;
    }
    bool valid = true;
    objects().visit([&](OpenRecord &row) {
        if (row.state != OpenRecord::grant)
            return;
        auto *file = objects().find(row.lease.object);
        if (!file || file->state == OpenRecord::grant)
            valid = false;
        else
            ++file->references;
    });
    return valid ? Status::ok : Status::invalid;
}

u32 Catalog::private_cluster() const {
    return header().cluster;
}

void Catalog::private_cluster(u32 cluster) {
    __atomic_store_n(&header().cluster, cluster, __ATOMIC_RELEASE);
}

Result<OpenRecord *> Catalog::reserve() {
    if (header().serial == UINT64_MAX)
        return std::unexpected(Status::limit);
    if (!partial_) {
        const auto at = pages().vacancy();
        if (at >= memory_.bytes)
            return std::unexpected(Status::limit);
        if (const auto rc = memory_.populate(at); rc != Status::ok)
            return std::unexpected(rc);
        auto *p = ::new (&page(at)) Page{};
        if (!pages().insert(*p))
            __builtin_trap();
        admit(*p);
    }
    auto &p = page(partial_);
    const auto i = std::countr_zero(~p.index.occupied);
    p.index.occupied |= u64{1} << i;
    if (p.full())
        unlink(p);
    auto &row = p.rows[i];
    row = {};
    row.id = __atomic_add_fetch(&header().serial, 1, __ATOMIC_RELAXED);
    return &row;
}

void Catalog::release(OpenRecord &row) {
    if (row.state) {
        if (row.state == OpenRecord::grant)
            --objects().find(row.lease.object)->references;
        else if (row.state != OpenRecord::interrupted)
            locations().erase(row);
        objects().erase(row);
        row.publish(OpenRecord::vacant);
    }
    const auto at = align_down(offset(&row));
    auto &p = page(at);
    if (p.full())
        admit(p);
    p.index.occupied &= ~(u64{1} << (&row - p.rows));
    if (!p.index.occupied) {
        unlink(p);
        pages().erase(p);
        (void)memory_.discard(at);
    }
}

void Catalog::activate(OpenRecord &grant, OpenRecord &file, u64 rights) {
    ::new (&grant.lease) OpenRecord::Lease{file.id, rights};
    ++file.references;
    if (!objects().insert(grant))
        __builtin_trap();
    grant.publish(OpenRecord::grant);
}

void Catalog::suspend(OpenRecord &file) {
    locations().erase(file);
    file.publish(OpenRecord::interrupted);
}

void Catalog::publish(OpenRecord &file, Reference where, OpenRecord::State kind) {
    if (file.state == OpenRecord::vacant && !objects().insert(file))
        __builtin_trap();
    file.where = where;
    if (!locations().insert(file))
        __builtin_trap();
    file.publish(kind);
}

Result<OpenRecord *> Catalog::lookup(Reference where) {
    auto *item = locations().find(where.position());
    if (item && item->where != where)
        return std::unexpected(Status::interrupted);
    return item;
}

Result<OpenRecord *> Catalog::access(u64 key, u64 rights) {
    auto *grant = objects().find(key);
    if (!grant || grant->state != OpenRecord::grant || (grant->lease.rights & rights) != rights)
        return std::unexpected(Status::denied);
    auto *file = objects().find(grant->lease.object);
    if (!file || file->state == OpenRecord::interrupted)
        return std::unexpected(Status::interrupted);
    return file;
}
} // namespace services::fat32
