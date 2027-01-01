#pragma once
#include <xc/elf/header.hpp>

namespace xc::elf {
// The first process enters at a fixed user address. Its runtime owns
// TLS and any other metadata beyond the loadable segments.
class Root {
    Headers headers_{};

  public:
    bool parse(Bytes file) {
        Headers next;
        if (!next.parse(file) || next.header().type != executable)
            return false;
        bool entry_valid = false;
        u64 first = page_size;
        for (usize i = 0; i < next.header().phnum; ++i) {
            const auto &s = next[i];
            if (s.type == Segment::interp || s.type == Segment::dynamic)
                return false;
            if (s.type != Segment::load)
                continue;
            if (!s.fits(file, 1ull << 47))
                return false;
            if (!s.memsz)
                continue;
            if (!s.mappable(first))
                return false;
            first = align_up(s.vaddr + s.memsz);
            entry_valid |= s.contains_entry(next.header().entry);
        }
        if (!entry_valid)
            return false;
        headers_ = next;
        return true;
    }

    u64 entry() const { return headers_.header().entry; }

    bool load(auto &&emit) const { return headers_.load(emit); }
};
} // namespace xc::elf
