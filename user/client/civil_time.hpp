#pragma once
#include "discovery.hpp"
#include "protocol/civil_time.hpp"
#include <xc/events.hpp>
#include <xc/objects.hpp>

namespace services::civil {
// Only applications that read civil time need a mapping. Concurrent
// initializers drop their losing mappings. The address space owns the
// published read-only view through all user exit callbacks and fork.
inline Result<u64> now() {
    static constinit u64 address{};
    auto base = __atomic_load_n(&address, __ATOMIC_ACQUIRE);
    if (!base) {
        auto memory = service(Slot::civil_clock);
        if (!memory)
            return std::unexpected(Status::unavailable);
        auto page =
            Mapping::create({.length = page_size, .memory = memory, .access = Access::read});
        if (!page)
            return std::unexpected(page.error());
        if (__atomic_compare_exchange_n(&address, &base, page->address(), false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE))
            base = page->release();
    }
    return reinterpret_cast<const Clock *>(base)->read(clock_ns);
}

inline Status adjust(Op op, u64 utc = 0) {
    const auto handle = service(Slot::rtc);
    if (!handle)
        return Status::denied;
    auto call = message(op);
    call.args[0] = utc;
    return request(handle, call).status;
}
} // namespace services::civil
