#pragma once
#include <xc/abi.hpp>

namespace xc {
struct Rings {
    abi::Submissions *submissions;
    const abi::Completions *completions;
};

namespace detail {
// Native TCB prefix. The compiler owns the negative offsets used
// for module TLS. The runtime owns this positive part.
struct ThreadHeader {
    void *self;
    Rings rings;
};

static_assert(offsetof(ThreadHeader, self) == 0);
static_assert(offsetof(ThreadHeader, rings) == sizeof(void *));
} // namespace detail

inline Rings current_rings() {
    const auto &rings =
        *reinterpret_cast<const __seg_fs Rings *>(offsetof(detail::ThreadHeader, rings));
    return {rings.submissions, rings.completions};
}

// Requires an initialized runtime. A raw register query is a separate
// kernel operation, also valid before the CRT publishes the TCB.
inline u64 thread_pointer() {
    return reinterpret_cast<u64>(__builtin_thread_pointer());
}
} // namespace xc
