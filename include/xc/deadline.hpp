#pragma once
#include <xc/clock.hpp>
#include <xc/program.hpp>

namespace xc {
const abi::Initial &environment();

namespace detail {
inline const abi::Clock &clock_page(const abi::Initial &startup = environment()) {
    return *reinterpret_cast<const abi::Clock *>(startup.clock_address);
}
} // namespace detail

inline u64 clock_ns() {
    return monotonic::read(detail::clock_page());
}

inline u64 clock_ms() {
    return clock_ns() / monotonic::ms;
}

// One absolute timestamp survives migration, retries and handoff. Zero
// polls and the all-ones sentinel never arms a timer or reads the clock.
class Deadline {
    u64 end_{forever};

    explicit constexpr Deadline(u64 end) : end_(end) {}

  public:
    constexpr Deadline() = default;

    static constexpr Deadline at_ns(u64 end) { return Deadline{end}; }

    static Deadline after_ns(u64 duration_ns) {
        if (!duration_ns || duration_ns == forever)
            return at_ns(duration_ns);
        const auto &page = detail::clock_page();
        return at_ns(monotonic::after(monotonic::read(page), duration_ns, page.uncertainty_ns));
    }

    static Deadline after(u64 duration_ms) {
        return after_ns(monotonic::milliseconds(duration_ms));
    }

    constexpr bool finite() const { return end_ != forever; }

    constexpr u64 absolute_ns() const { return end_; }

    constexpr u64 remaining_ns(u64 now) const {
        return !finite() ? forever : now < end_ ? end_ - now : 0;
    }

    u64 remaining_ns() const { return end_ && finite() ? remaining_ns(clock_ns()) : end_; }

    u64 remaining() const { return monotonic::ceil_ms(remaining_ns()); }
};
} // namespace xc
