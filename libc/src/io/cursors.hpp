#pragma once
#include <xc/objects.hpp>
#include <xc/shared_mutex.hpp>
#include <bit>
#include <sys/types.h>

namespace xc::libc::io {
// Publish a complete, nonnegative position and status together. An
// interrupted owner leaves either the preceding or the new value.
struct Cursor {
    SharedMutex mutex;
    u64 state{};

    static constexpr u64 append_bit = u64{1} << 63;

    bool append() const { return state & append_bit; }

    off_t position() const { return off_t(state & ~append_bit); }

    void set(off_t offset, bool at_end) {
        __atomic_store_n(&state, u64(offset) | (at_end ? append_bit : 0), __ATOMIC_RELEASE);
    }
};

struct Cursors {
    static constexpr unsigned count = page_size / sizeof(Cursor);
    Cursor slots[count];
};

static_assert(sizeof(Cursors) == page_size && Cursors::count % 64 == 0);

// Only the contents of a cursor page are shared. The list, allocation
// generation and occupancy belong to the local descriptor table.
class CursorPool {
  public:
    struct Page {
        Mapping mapping;
        Page *previous{}, *next{};
        u64 generation{};
        u64 used[Cursors::count / 64]{};
        unsigned live{};
    };

    struct Slot {
        Page *page;
        unsigned index;

        Cursor &get() const { return page->mapping.data<Cursors>()->slots[index]; }
    };

  private:
    Page *first_{};
    u64 generation_{};

    void push(Page &page) {
        page.previous = nullptr;
        page.next = first_;
        if (first_)
            first_->previous = &page;
        first_ = &page;
    }

    void unlink(Page &page) {
        if (page.previous)
            page.previous->next = page.next;
        else
            first_ = page.next;
        if (page.next)
            page.next->previous = page.previous;
    }

  public:
    bool available() const { return first_; }

    void attach(Page &page) {
        page.generation = generation_;
        push(page);
    }

    Slot take() {
        auto &page = *first_;
        unsigned word = 0;
        while (page.used[word] == ~u64{})
            ++word;
        auto &bits = page.used[word];
        const auto index = word * 64 + std::countr_zero(~bits);
        bits |= bits + 1;
        if (++page.live == Cursors::count)
            unlink(page);
        return {&page, index};
    }

    // True transfers the empty page back to the owner for unmapping.
    [[nodiscard]] bool drop(Slot slot) {
        auto &page = *slot.page;
        if (page.generation == generation_) {
            if (page.live == 1)
                unlink(page);
            else if (page.live == Cursors::count)
                push(page);
            page.used[slot.index / 64] &= ~(u64{1} << (slot.index % 64));
        }
        return --page.live == 0;
    }

    // Parent and child can both keep using live cursors. Neither can
    // recycle a slot that the other process might still be using.
    void inherited() {
        ++generation_;
        first_ = nullptr;
    }
};
} // namespace xc::libc::io
