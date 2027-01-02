#pragma once
#include <xc/abi.hpp>

namespace xc::abi {
// Addresses are in the constructor, except placement destinations,
// the instruction pointer and the targets of writes and seals.
template <class T> struct Input {
    u64 address{}, count{};

    static Input from(const T *elements, usize length) {
        return {reinterpret_cast<u64>(elements), length};
    }
};

enum class Source : u32 { zero, bytes, shared, snapshot };

struct Placement {
    u64 address{}, length{};
    Access access{};
    Source source{};
    // Bytes start at 'from' and initialize the destination at 'offset'.
    // A shared range uses an object handle and an object offset instead.
    // A snapshot uses 'from' as the first page of a private range.
    u64 from{}, offset{}, bytes{};
};

struct Write {
    u64 address, value;
};

struct Seal {
    u64 address, length;
    Access access;
};

enum class Budget : u32 { ordinary, reserve };

// Limit the synchronous copy in a single construction request. Larger
// immutable inputs belong in a view or a separately mapped object.
inline constexpr usize max_context_bytes = 16 * page_size;

struct Launch {
    TaskLimits tasks{};
    u32 handle_slots{~u32{}};
    u32 inbox{default_inbox};
    Budget budget{};
    // Init chooses the launcher's rights. An issuer-only grant is a leaf.
    Rights delegate{};
    Handle listen{};
    // Absent for ordinary launches. A delivered request may delegate the
    // sender's subject for exactly one child, including when unassigned.
    ReplyToken on_behalf{};
    Grant grants[grant_count]{};
    u64 label{};
    u64 entry{}, stack_size{};
    Input<Placement> placements{};
    Input<Write> writes{};
    Input<Seal> seals{};
    Input<u8> context{};
    // Optional page-aligned, immutable view to share at a free address.
    Input<u8> view{};
};
} // namespace xc::abi
