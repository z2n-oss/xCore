#pragma once
#include <xc/calendar.hpp>
#include <xc/result.hpp>

namespace rtc {
using namespace xc;

struct Sample {
    u8 mode, century, year, month, date, hour, minute, second;
    bool operator==(const Sample &) const = default;

    [[nodiscard]] constexpr Result<u64> decode() const {
        if (mode & 0x80)
            return std::unexpected(Status::unavailable);
        const auto number = [binary = mode & 4](u8 raw) -> unsigned {
            if (binary)
                return raw;
            const unsigned high = raw >> 4, low = raw & 15;
            return high > 9 || low > 9 ? 256 : high * 10 + low;
        };
        const auto yy = number(year), cc = number(century);
        if (yy > 99 || cc < 19 || cc > 22)
            return std::unexpected(Status::invalid);
        unsigned h = number(hour);
        if (!(mode & 2)) {
            h = number(hour & 0x7f);
            if (h == 0 || h > 12)
                return std::unexpected(Status::invalid);
            h = h % 12 + ((hour & 0x80) ? 12 : 0);
        }
        const calendar::Date value{100 * cc + yy,  number(month), number(date), h,
                                   number(minute), number(second)};
        if (!value.valid())
            return std::unexpected(Status::invalid);
        const auto seconds = value.seconds();
        if (seconds < 0 || u64(seconds) > INT64_MAX / calendar::nanoseconds)
            return std::unexpected(Status::too_large);
        return u64(seconds) * calendar::nanoseconds;
    }
};

// A preemption can span the entire update window. Require equal complete
// samples and check the hardware update bit around each one.
template <class Read> Result<u64> sample(Read read) {
    const auto busy = [&] { return read(0x0a) & 0x80; };
    const auto fields = [&] {
        return Sample{read(0x0b), read(0x32), read(0x09), read(0x08),
                      read(0x07), read(0x04), read(0x02), read(0x00)};
    };
    if (!(read(0x0d) & 0x80))
        return std::unexpected(Status::unavailable);
    if (busy())
        return std::unexpected(Status::busy);
    const auto first = fields();
    if (busy() || fields() != first || busy())
        return std::unexpected(Status::busy);
    return first.decode();
}
} // namespace rtc
