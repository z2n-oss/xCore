#pragma once
#include "cursors.hpp"

namespace xc::libc::io {
struct Description {
    const int access;
    const u32 device{}; // Stable mount identity shared by stat and fstat.
    Cursor *cursor{};
    Handle port{};
    CursorPool::Slot slot{};
    UniqueHandle lease{};
    u64 references{1};

    bool terminal() const { return !slot.page; }
};

struct Input {
    u32 remaining{};
    char data[abi::max_text]{};
};

// The input description's guard protects the unconsumed event suffix.
Input &terminal_input();

// Name operations can temporarily own a long-path grant without a
// descriptor. Prevent a fork from copying that transient ownership.
struct [[nodiscard]] NameOperation {
    NameOperation();
    NameOperation(const NameOperation &) = delete;
    ~NameOperation();
};

void release(Description *file);
using Reference = UniqueResource<Description *, release>;
[[nodiscard]] Reference acquire(int fd);

// Neither the descriptor nor the provisional lease is visible until
// publish. Every failure path relinquishes both and releases the cursor.
struct Pending {
    int fd;
    Description *file;

    explicit operator bool() const { return file; }

    bool operator==(const Pending &) const = default;
};

void abandon(Pending pending);
using Reservation = UniqueResource<Pending, abandon>;
[[nodiscard]] Result<Reservation> reserve(int flags, Handle port, u32 device);
int publish(Reservation reservation);
} // namespace xc::libc::io
