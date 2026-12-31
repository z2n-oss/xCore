#pragma once
#include "slots.hpp"

namespace kernel::index {
// The owner serializes changes. Each page has an embedded next link
// and a word or small tree covering only that page. A return can never
// fail for lack of memory. Allocation order is intentionally unspecified.
template <class Page, unsigned Width> class Vacancies {
    Page *head_{};

  public:
    void insert(Page &page) {
        page.next = head_;
        head_ = &page;
    }

    Page *first() const { return head_; }

    // Preconditions: page is first() and contains a free slot.
    unsigned take(Page &page) {
        const auto offset = page.vacant.take();
        if (page.vacant.first() == Width)
            head_ = page.next;
        return offset;
    }

    bool give(Page &page, unsigned offset) {
        const bool full = page.vacant.first() == Width;
        if (!page.vacant.give(offset))
            return false;
        if (full)
            insert(page);
        return true;
    }
};
} // namespace kernel::index
