#pragma once
#include "arena.hpp"
#include <xc/ownership.hpp>

namespace services::fs {
enum class Write { replace, append, positional };

struct Written {
    usize offset, count;
};

// The pending link is independent of membership in both page indexes.
// Unpublished pages can be dropped without following an unfinished tree.
class PageList {
    Arena &arena_;
    u64 first_{};

  public:
    explicit PageList(Arena &arena) : arena_(arena) {}

    void add(Page &page) {
        page.header.pending = first_;
        first_ = arena_.ref(&page);
    }

    Page *pop() {
        if (!first_)
            return nullptr;
        auto &page = arena_.at<Page>(first_);
        first_ = page.header.pending;
        return &page;
    }

    void discard() {
        while (auto *page = pop())
            arena_.drop(*page);
    }
};

class Blocks {
    Arena &arena_;
    Inode &file_;

    auto blocks() const {
        return Ordered<Page, &Page::number>(arena_.base(), file_.contents,
                                            offsetof(Page, data.block.order));
    }

    // Preserve the unchanged parts of this block only. Unmapped prefixes
    // and suffixes must stay zero after any future extension of the file.
    static void stage(Page &page, const Record &next, u64 number, Page *old, usize at,
                      Bytes patch) {
        auto &data = page.data;
        data.block = {next.id, number, next.revision, {}};
        const auto after = at + patch.size;
        if (old) {
            memcpy(data.bytes, old->data.bytes, at);
            memcpy(data.bytes + after, old->data.bytes + after, block_size - after);
        } else {
            memset(data.bytes, 0, at);
            memset(data.bytes + after, 0, block_size - after);
        }
        memcpy(data.bytes + at, patch.data, patch.size);
        page.header.publish(Header::data);
    }

  public:
    Blocks(Arena &arena, Inode &file) : arena_(arena), file_(file) {}

    void clear() {
        PageList pages(arena_);
        blocks().visit([&](Page &page) { pages.add(page); });
        file_.contents = 0;
        pages.discard();
    }

    bool recover(Page &page, PageList &obsolete) {
        const auto &record = file_.record;
        const auto &block = page.data.block;
        if (file_.directory())
            return false;
        if (block.revision < record.floor || block.revision > record.revision) {
            obsolete.add(page);
            return true;
        }
        if (!record.length || block.number > (record.length - 1) / block_size)
            return false;
        if (auto *prior = blocks().find(block.number)) {
            if (prior->data.block.revision == block.revision)
                return false;
            if (prior->data.block.revision > block.revision) {
                obsolete.add(page);
                return true;
            }
            blocks().erase(*prior);
            obsolete.add(*prior);
        }
        return blocks().insert(page);
    }

    // An interruption just before publishing the new length may have
    // touched this hidden suffix. A later sparse write must not reveal it.
    void trim() {
        const auto size = file_.record.length;
        if (const auto end = size % block_size)
            if (auto *page = blocks().find(size / block_size))
                memset(page->data.bytes + end, 0, block_size - end);
    }

    usize read(usize position, u8 *out, usize size) const {
        if (position >= file_.record.length)
            return 0;
        size = min(size, file_.record.length - position);
        for (usize done = 0; done < size;) {
            const auto offset = position + done;
            const auto at = offset % block_size;
            const auto n = min(size - done, block_size - at);
            if (const auto *page = blocks().find(offset / block_size))
                memcpy(out + done, page->data.bytes + at, n);
            else
                memset(out + done, 0, n);
            done += n;
        }
        return size;
    }

    Result<Written> write(Record next, usize position, Bytes bytes, Write mode) {
        const bool replacing = mode == Write::replace;
        const auto offset = mode == Write::append ? next.length : position;
        if (!replacing && !bytes.size)
            return Written{offset, 0};
        if (offset > INT64_MAX || bytes.size > INT64_MAX - offset || next.revision == ~u64{})
            return std::unexpected(Status::too_large);
        const auto old_size = next.length;
        ++next.revision;
        if (replacing)
            next.floor = next.revision;
        next.length = max(replacing ? 0 : old_size, offset + bytes.size);

        PageList staged(arena_);
        ScopeExit rollback{[&] { staged.discard(); }};
        u8 *tail = nullptr;
        usize extension = 0;
        for (usize done = 0; done < bytes.size;) {
            const auto pos = offset + done;
            const auto number = pos / block_size;
            const auto at = pos % block_size;
            const auto n = min(bytes.size - done, block_size - at);
            auto *old = replacing ? nullptr : blocks().find(number);
            if (old && pos >= old_size) {
                // Only the first fragment can extend the old final block.
                tail = old->data.bytes + at;
                extension = n;
            } else {
                auto fresh = arena_.take();
                if (!fresh)
                    return std::unexpected(fresh.error());
                staged.add(**fresh);
                stage(**fresh, next, number, old, at, {bytes.data + done, n});
            }
            done += n;
        }

        // All fallible work precedes publication. After a crash the record
        // alone selects the newest committed version of each logical block.
        if (tail)
            memcpy(tail, bytes.data, extension);
        arena_.commit(file_, next);
        rollback.release();
        if (replacing)
            clear();
        while (auto *page = staged.pop()) {
            if (auto *old = blocks().find(page->number())) {
                blocks().erase(*old);
                arena_.drop(*old);
            }
            if (!blocks().insert(*page))
                __builtin_trap();
        }
        return Written{offset, bytes.size};
    }
};
} // namespace services::fs
