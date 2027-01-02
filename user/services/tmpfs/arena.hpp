#pragma once
#include "metadata.hpp"
#include <bit>
#include <new>

namespace services::fs {
// Offsets are page aligned. A successful population or enumeration also
// installs this writer's translation. Never fault in a hole to inspect it.
struct Backing {
    u8 *base;
    usize bytes;

    Status populate(u64 offset) const;
    Status discard(u64 offset) const;
    Result<u64> next(u64 offset) const;
};

class Arena {
    Backing memory_;
    u64 pages_{}, partial_{};

    auto pages() {
        return Ordered<Page, nullptr>(memory_.base, pages_, offsetof(Page, header.resident));
    }

    Status format() {
        auto &meta = super();
        __atomic_exchange_n(&meta.magic, Super::formatting, __ATOMIC_ACQ_REL);
        auto status = memory_.populate(page_size);
        if (status != Status::ok)
            return status;
        auto &first = at<Page>(page_size);
        auto *slab = ::new (&first.slab) Slab{};
        for (u64 id = 1; id <= 3; ++id) {
            auto &r = slab->slots[id - 1].record;
            r.id = id;
            r.parent = root;
            r.type = Type::directory;
            const auto *name = id == root ? "/" : id == boot_directory ? "boot" : "tmp";
            r.size = length(name);
            memcpy(r.name, name, r.size + 1);
        }
        first.header.publish(Header::slab);
        meta.serial = 3;
        meta.edit = {};
        __atomic_store_n(&meta.magic, Super::signature, __ATOMIC_RELEASE);
        return Status::ok;
    }

    void unlink(Page &page) {
        auto &space = page.slab.space;
        if (space.previous)
            at<Page>(space.previous).slab.space.next = space.next;
        else
            partial_ = space.next;
        if (space.next)
            at<Page>(space.next).slab.space.previous = space.previous;
    }

    static bool full(const Vacancies &space) { return space.occupied == low_bits(slots_per_page); }

    Inode *slot(u64 offset) {
        const auto start = align_down(offset);
        const auto delta = offset - start;
        if (delta < offsetof(Page, slab.slots))
            return nullptr;
        const auto relative = delta - offsetof(Page, slab.slots);
        const auto index = relative / sizeof(Inode);
        auto *page = pages().find(start);
        if (!page || page->header.kind != Header::slab || relative % sizeof(Inode) ||
            index >= slots_per_page)
            return nullptr;
        return &page->slab.slots[index];
    }

    void apply(Inode &source, Inode *victim) {
        if (victim)
            victim->record.remove();
        source.record = super().edit.record;
    }

  public:
    explicit Arena(Backing memory) : memory_(memory) {}

    u8 *base() const { return memory_.base; }

    Super &super() const { return *reinterpret_cast<Super *>(base()); }

    template <class T> T &at(u64 offset) const { return *reinterpret_cast<T *>(base() + offset); }

    u64 ref(const void *pointer) const { return static_cast<const u8 *>(pointer) - base(); }

    // A poisoned superblock must never be mistaken for a fresh volume.
    Status attach() {
        if (!base() || u64(base()) % page_size || memory_.bytes % page_size ||
            memory_.bytes < 2 * page_size || memory_.bytes > ~u64{} - u64(base()))
            return Status::invalid;
        auto first = memory_.next(0);
        if (!first) {
            if (first.error() != Status::missing)
                return first.error();
            const auto status = memory_.populate(0);
            if (status != Status::ok)
                return status;
        } else if (*first)
            return Status::invalid;
        const auto magic = __atomic_load_n(&super().magic, __ATOMIC_ACQUIRE);
        if (!magic || magic == Super::formatting) {
            const auto beyond = magic ? 2 * page_size : page_size;
            if (beyond < memory_.bytes) {
                const auto other = memory_.next(beyond);
                if (other || other.error() != Status::missing)
                    return other ? Status::invalid : other.error();
            }
            const auto status = format();
            if (status != Status::ok)
                return status;
        } else if (magic != Super::signature)
            return Status::invalid;
        if (super().serial < 3 || super().serial > FileKey::last)
            return Status::invalid;
        for (u64 cursor = page_size; cursor < memory_.bytes;) {
            const auto location = memory_.next(cursor);
            if (!location)
                return location.error() == Status::missing ? Status::ok : location.error();
            if (*location < cursor || *location >= memory_.bytes || *location % page_size)
                return Status::invalid;
            auto &page = at<Page>(*location);
            if (page.header.kind > Header::data || !pages().insert(page))
                return Status::invalid;
            cursor = *location + page_size;
        }
        return Status::ok;
    }

    // Check both physical references before touching an interrupted edit.
    // Invalid metadata never causes a reformat or the release of live data.
    bool replay(auto validate) {
        const auto &edit = super().edit;
        if (!__atomic_load_n(&edit.source, __ATOMIC_ACQUIRE))
            return validate();
        auto *source = slot(edit.source);
        auto *victim = edit.victim ? slot(edit.victim) : nullptr;
        if (!source || !edit.record.id || (edit.victim && (!victim || victim == source)))
            return false;
        const auto before = source->record;
        const auto replaced = victim ? victim->record : Record{};
        apply(*source, victim);
        if (!validate()) {
            source->record = before;
            if (victim)
                victim->record = replaced;
            return false;
        }
        super().publish(0);
        return true;
    }

    void commit(Inode &source, const Record &record, Inode *victim = nullptr) {
        auto &meta = super();
        meta.edit.record = record;
        meta.edit.victim = victim ? ref(victim) : 0;
        meta.publish(ref(&source));
        apply(source, victim);
        meta.publish(0);
    }

    void visit(auto inspect) { pages().visit(inspect); }

    void admit(Page &page) {
        auto &space = page.slab.space;
        if (!full(space)) {
            space.previous = 0;
            space.next = partial_;
            if (partial_)
                at<Page>(partial_).slab.space.previous = ref(&page);
            partial_ = ref(&page);
        }
    }

    Result<Page *> take() {
        const auto offset = pages().vacancy();
        if (offset >= memory_.bytes)
            return std::unexpected(Status::limit);
        if (const auto status = memory_.populate(offset); status != Status::ok)
            return std::unexpected(status);
        auto &page = at<Page>(offset);
        if (!pages().insert(page))
            __builtin_trap();
        return &page;
    }

    void drop(Page &page) {
        pages().erase(page);
        page.header.publish(Header::vacant);
        // A failed discard leaves an unreferenced, reusable page. Recovery
        // can also discard it before serving any requests.
        (void)memory_.discard(ref(&page));
    }

    Result<Inode *> reserve() {
        if (!partial_) {
            auto fresh = take();
            if (!fresh)
                return std::unexpected(fresh.error());
            ::new (&(*fresh)->slab) Slab{};
            (*fresh)->header.publish(Header::slab);
            admit(**fresh);
        }
        auto &page = at<Page>(partial_);
        auto &slab = page.slab;
        const auto index = std::countr_zero(~slab.space.occupied);
        slab.space.occupied |= u64{1} << index;
        if (full(slab.space))
            unlink(page);
        auto &slot = slab.slots[index];
        slot = {};
        return &slot;
    }

    // The durable row was cleared before releasing its derived index.
    void release(Inode &slot) {
        auto &page = at<Page>(align_down(ref(&slot)));
        auto &slab = page.slab;
        const bool was_full = full(slab.space);
        slab.space.occupied &= ~(u64{1} << (&slot - slab.slots));
        if (was_full)
            admit(page);
        if (!slab.space.occupied) {
            unlink(page);
            drop(page);
        }
    }
};
} // namespace services::fs
