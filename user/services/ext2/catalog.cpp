#include "catalog.hpp"
#include "protocol/files.hpp"
#include <xc/text.hpp>
#include <bit>
#include <new>

namespace services::ext2 {
namespace {
u64 identity(const Inode &node) {
    return (u64(node.generation) << 32) | node.number;
}

Text<21> name(u64 file) {
    Text<21> result;
    result.decimal(file);
    return result;
}

bool valid_rights(u64 rights) {
    return rights && !(rights & ~fs::access_mask);
}
} // namespace

struct Catalog::Header {
    static constexpr u64 signature = 0x584345324f504e01; // XCE2OPN v1
    u64 magic, volume, directory, issued;
};

struct Catalog::Grant {
    // key is zero until the checked open commits. Issued keys never repeat,
    // even if the listener dies between binding and publishing one.
    u64 key, file, rights;

    // Everything below is rebuilt on each attachment. One grant per file
    // heads its independent opens and carries the recovered orphan state.
    fs::Links by_key, by_file;
    u64 previous, next, expired;
    bool hidden;

    u64 id() const { return key; }

    u64 object() const { return file; }
};

struct Catalog::Page {
    struct Index {
        fs::Links resident, partial;
        u64 occupied;
    } index;

    static constexpr usize count = (page_size - sizeof(Index)) / sizeof(Grant);
    static_assert(count && count <= 64);
    Grant rows[count];

    bool full() const { return index.occupied == low_bits(count); }
};

Catalog::Header &Catalog::header() const {
    return *reinterpret_cast<Header *>(memory_.base);
}

Catalog::Grant &Catalog::grant(u64 at) const {
    return *reinterpret_cast<Grant *>(memory_.base + at);
}

u64 Catalog::offset(const void *item) const {
    return static_cast<const u8 *>(item) - memory_.base;
}

auto Catalog::pages() {
    static_assert(sizeof(Page) <= page_size);
    return fs::Ordered<Page, nullptr>(memory_.base, resident_, offsetof(Page, index.resident));
}

auto Catalog::partial() {
    return fs::Ordered<Page, nullptr>(memory_.base, partial_, offsetof(Page, index.partial));
}

auto Catalog::keys() {
    return fs::Ordered<Grant, &Grant::id>(memory_.base, keys_, offsetof(Grant, by_key));
}

auto Catalog::files() {
    return fs::Ordered<Grant, &Grant::object>(memory_.base, files_, offsetof(Grant, by_file));
}

bool Catalog::index(Grant &row) {
    if (!keys().insert(row))
        return false;
    row.previous = row.next = 0;
    row.hidden = false;
    auto *head = files().find(row.file);
    if (!head)
        return files().insert(row);
    row.previous = offset(head);
    row.next = head->next;
    if (row.next)
        grant(row.next).previous = offset(&row);
    head->next = offset(&row);
    return true;
}

Status Catalog::recover(Page &page) {
    page.index = {};
    for (auto &row : page.rows) {
        const auto key = __atomic_load_n(&row.key, __ATOMIC_ACQUIRE);
        if (!key)
            continue;
        if (key > header().issued || !valid_rights(row.rights) || !disk_.valid_inode(u32(row.file)))
            return Status::invalid;
        auto live = leases_.live(key);
        if (!live)
            return live.error();
        if (!*live) {
            __atomic_store_n(&row.key, 0, __ATOMIC_RELEASE);
            continue;
        }
        if (!index(row))
            return Status::invalid;
        page.index.occupied |= u64{1} << (&row - page.rows);
    }
    if (!page.index.occupied)
        return memory_.discard(offset(&page));
    if (!pages().insert(page) || (!page.full() && !partial().insert(page)))
        return Status::invalid;
    return Status::ok;
}

Status Catalog::restore() {
    if (!memory_.base || u64(memory_.base) % page_size || memory_.bytes % page_size ||
        memory_.bytes < 2 * page_size || memory_.bytes > UINT64_MAX - u64(memory_.base))
        return Status::invalid;
    auto first = memory_.next(0);
    if (!first) {
        if (first.error() != Status::missing)
            return first.error();
        if (auto rc = memory_.populate(0); rc != Status::ok)
            return rc;
    } else if (*first) {
        return Status::invalid;
    }

    auto &h = header();
    const auto magic = __atomic_load_n(&h.magic, __ATOMIC_ACQUIRE);
    if (!magic) {
        auto other = memory_.next(page_size);
        if (other || h.issued)
            return Status::invalid;
        if (other.error() != Status::missing)
            return other.error();
        h.volume = disk_.serial();
        h.directory = identity(orphanage_);
        __atomic_store_n(&h.magic, Header::signature, __ATOMIC_RELEASE);
        return Status::ok;
    }
    if (magic != Header::signature || h.volume != disk_.serial() ||
        h.directory != identity(orphanage_))
        return Status::invalid;
    for (u64 at = page_size; at < memory_.bytes;) {
        auto next = memory_.next(at);
        if (!next)
            return next.error() == Status::missing ? Status::ok : next.error();
        if (*next < at || *next >= memory_.bytes || *next % page_size)
            return Status::invalid;
        auto &page = *reinterpret_cast<Page *>(memory_.base + *next);
        if (auto rc = recover(page); rc != Status::ok)
            return rc;
        at = *next + page_size;
    }
    return Status::ok;
}

Result<Catalog::Grant *> Catalog::reserve() {
    auto *p = partial().nth(0);
    if (!p) {
        const auto at = pages().vacancy();
        if (at >= memory_.bytes)
            return std::unexpected(Status::limit);
        if (auto rc = memory_.populate(at); rc != Status::ok)
            return std::unexpected(rc);
        p = ::new (memory_.base + at) Page{};
        if (!pages().insert(*p) || !partial().insert(*p))
            __builtin_trap();
    }
    const auto bit = std::countr_zero(~p->index.occupied);
    p->index.occupied |= u64{1} << bit;
    if (p->full())
        partial().erase(*p);
    return &p->rows[bit];
}

void Catalog::discard(Grant &row) {
    const auto at = align_down(offset(&row));
    auto &page = *reinterpret_cast<Page *>(memory_.base + at);
    __atomic_exchange_n(&row.key, 0, __ATOMIC_ACQ_REL);
    if (page.full() && !partial().insert(page))
        __builtin_trap();
    page.index.occupied &= ~(u64{1} << (&row - page.rows));
    if (!page.index.occupied) {
        partial().erase(page);
        pages().erase(page);
        (void)memory_.discard(at);
    }
}

Catalog::Pending::Pending(Pending &&other) noexcept
    : owner_(other.owner_), row_(other.row_), key_(other.key_) {
    other.owner_ = nullptr;
}

Catalog::Pending::~Pending() {
    if (owner_)
        owner_->discard(*row_);
}

void Catalog::Pending::publish(const Inode &node) noexcept {
    if (!owner_ || !node.regular() || !owner_->disk_.valid_inode(node.number))
        __builtin_trap();
    row_->file = identity(node);
    __atomic_store_n(&row_->key, key_, __ATOMIC_RELEASE);
    if (!owner_->index(*row_))
        __builtin_trap();
    owner_ = nullptr;
}

Result<Catalog::Pending> Catalog::bind(abi::ReplyToken token, Handle lease, u64 rights) {
    if (!ready_ || !lease || !valid_rights(rights))
        return std::unexpected(Status::invalid);
    if ((rights & fs::writable) && disk_.read_only())
        return std::unexpected(Status::read_only);
    if (header().issued == UINT64_MAX)
        return std::unexpected(Status::limit);
    auto row = reserve();
    if (!row)
        return std::unexpected(row.error());
    const u64 key = __atomic_add_fetch(&header().issued, 1, __ATOMIC_RELAXED);
    (*row)->rights = rights;
    Pending pending(*this, **row, key);
    if (auto rc = leases_.bind(token, lease, key); rc != Status::ok)
        return std::unexpected(rc);
    const auto live = leases_.live(key);
    if (!live || !*live)
        return std::unexpected(live ? Status::cancelled : live.error());
    return pending;
}

Result<Inode> Catalog::access(u64 key, u64 rights) {
    const auto *row = ready_ ? keys().find(key) : nullptr;
    if (!row || (row->rights & rights) != rights)
        return std::unexpected(Status::denied);
    auto node = disk_.inode(u32(row->file));
    if (!node)
        return std::unexpected(node.error() == Status::missing ? Status::interrupted
                                                               : node.error());
    if (!node->regular() || identity(*node) != row->file)
        return std::unexpected(Status::interrupted);
    return node;
}

bool Catalog::opened(const Inode &node) {
    return ready_ && files().find(identity(node));
}

u16 Catalog::visible_links(const Inode &node) {
    const auto *head = ready_ ? files().find(identity(node)) : nullptr;
    return head && head->hidden && node.links ? node.links - 1 : node.links;
}

Status Catalog::preserve(Inode &node) {
    if (!ready_ || !node.regular() || !node.links)
        return Status::invalid;
    auto *head = files().find(identity(node));
    if (!head || node.links != 1)
        return Status::ok;
    if (head->hidden)
        return Status::conflict;
    Directory dir(disk_);
    if (auto rc = dir.insert(orphanage_, name(head->file).c_str(), node); rc != Status::ok)
        return rc;
    ++node.links;
    if (auto rc = disk_.save(node); rc != Status::ok)
        return disk_.fail(rc);
    head->hidden = true;
    return Status::ok;
}

Status Catalog::undo(Inode &node) {
    auto *head = ready_ ? files().find(identity(node)) : nullptr;
    if (!head || !head->hidden)
        return Status::ok;
    if (node.links != 2)
        return Status::invalid;
    Directory dir(disk_);
    if (auto rc = dir.erase(orphanage_, name(head->file).c_str()); rc != Status::ok)
        return disk_.fail(rc);
    --node.links;
    if (auto rc = disk_.save(node); rc != Status::ok)
        return disk_.fail(rc);
    head->hidden = false;
    return Status::ok;
}

Status Catalog::reclaim(Inode &node, u64 cursor) {
    if (!node.regular() || node.links != 1)
        return disk_.fail();
    Directory dir(disk_);
    const auto item = name(identity(node));
    const auto removed = cursor ? dir.erase_at(orphanage_, cursor, item.c_str(), node.number)
                                : dir.erase(orphanage_, item.c_str());
    if (removed != Status::ok)
        return disk_.fail(removed);
    node.links = 0;
    if (auto rc = disk_.release(node); rc != Status::ok)
        return disk_.fail(rc);
    return Status::ok;
}

Status Catalog::close(Grant &row) {
    if (row.previous) {
        grant(row.previous).next = row.next;
        if (row.next)
            grant(row.next).previous = row.previous;
    } else {
        if (!row.next && row.hidden && !disk_.read_only()) {
            auto node = disk_.inode(u32(row.file));
            if (!node)
                return node.error();
            if (identity(*node) != row.file)
                return Status::interrupted;
            if (auto rc = reclaim(*node); rc != Status::ok)
                return rc;
        }
        files().erase(row);
        if (row.next) {
            auto &next = grant(row.next);
            next.previous = 0;
            next.hidden = row.hidden;
            if (!files().insert(next))
                __builtin_trap();
        }
    }
    keys().erase(row);
    discard(row);
    return Status::ok;
}

Status Catalog::collect() {
    if (!ready_)
        return Status::invalid;
    // Kernel notices coalesce. Query each *live* grant once, rearm before
    // deleting any row and ignore the historical allocation high water.
    u64 expired = 0;
    Status status = Status::ok;
    keys().visit([&](Grant &row) {
        if (status != Status::ok)
            return;
        const auto live = leases_.live(row.key);
        if (!live)
            status = live.error();
        else if (!*live) {
            row.expired = expired;
            expired = offset(&row);
        }
    });
    if (status != Status::ok)
        return status;
    while (expired) {
        auto &row = grant(expired);
        expired = row.expired;
        if (auto rc = close(row); rc != Status::ok)
            return rc;
    }
    return Status::ok;
}

Status Catalog::scan_orphans(bool sweep) {
    Directory dir(disk_);
    bool unmatched = false;
    u64 cursor = 0;
    for (;;) {
        auto item = dir.next(orphanage_, cursor);
        if (!item) {
            if (item.error() != Status::missing)
                return item.error();
            break;
        }
        if (equal(item->name, ".") || equal(item->name, ".."))
            continue;
        auto node = disk_.inode(item->number);
        if (!node)
            return node.error();
        if (!node->regular() || node->links != 1 ||
            !equal(item->name, name(identity(*node)).c_str()))
            return Status::bad_image;
        if (auto *head = files().find(identity(*node))) {
            if (!sweep && head->hidden)
                return Status::bad_image;
            head->hidden = true;
        } else if (sweep) {
            if (auto rc = reclaim(*node, cursor); rc != Status::ok)
                return rc;
        } else {
            unmatched = true;
        }
    }
    // Validate every name before removing any. An interrupted mount is
    // always read-only and must not attempt an automatic repair.
    if (unmatched && !disk_.read_only())
        return scan_orphans(true);
    return sweep ? disk_.sync() : Status::ok;
}

Status Catalog::attach() {
    if (ready_)
        return Status::busy;
    resident_ = partial_ = keys_ = files_ = 0;
    Directory dir(disk_);
    const auto root = disk_.inode(root_inode);
    if (!root)
        return root.error();
    auto number = dir.lookup(*root, ".orphans");
    if (!number)
        return number.error();
    const auto node = disk_.inode(*number);
    if (!node)
        return node.error();
    if (node->mode != (mode_directory | 0700) || node->uid || node->gid || node->links != 2 ||
        node->number == root_inode)
        return Status::denied;
    const auto parent = dir.lookup(*node, "..");
    if (!parent || *parent != root_inode)
        return parent ? Status::bad_image : parent.error();
    orphanage_ = *node;
    if (auto rc = restore(); rc != Status::ok)
        return rc;
    if (auto rc = scan_orphans(false); rc != Status::ok)
        return rc;
    ready_ = true;
    return Status::ok;
}
} // namespace services::ext2
