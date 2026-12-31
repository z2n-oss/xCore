#pragma once
#include <xc/boot/protocol.hpp>
#include <xc/memory.hpp>

namespace efi {
using namespace xc;
using boot::Range;

struct Descriptor {
    u32 type, reserved;
    u64 start, virtual_start, pages, attributes;
};

// Firmware need not return sorted descriptors. Heap sort keeps the fallback
// bounded without allocating or invalidating the final firmware map key.
inline void order(Range *ranges, usize count) {
    const auto sift = [&](usize parent, usize end) {
        const auto item = ranges[parent];
        while (parent < end / 2) {
            auto child = 2 * parent + 1;
            if (child + 1 < end && ranges[child].start < ranges[child + 1].start)
                ++child;
            if (item.start >= ranges[child].start)
                break;
            ranges[parent] = ranges[child];
            parent = child;
        }
        ranges[parent] = item;
    };
    for (usize i = count / 2; i; --i)
        sift(i - 1, count);
    while (count > 1) {
        const auto last = ranges[--count];
        ranges[count] = ranges[0];
        ranges[0] = last;
        sift(0, count);
    }
}

// Compact into the same reserved buffer. One range per descriptor at most.
// Read the entire current descriptor before overwriting its storage.
inline bool normalize(Range *ranges, usize bytes, usize stride, u32 &count) {
    static_assert(sizeof(Range) <= sizeof(Descriptor));
    if (!ranges || stride < sizeof(Descriptor) || bytes % stride || bytes / stride > ~u32{})
        return false;
    count = 0;
    bool ordered = true;
    for (usize offset = 0; offset < bytes; offset += stride) {
        Descriptor descriptor;
        memcpy(&descriptor, reinterpret_cast<u8 *>(ranges) + offset, sizeof(Descriptor));
        if (descriptor.type != 7 || !descriptor.pages)
            continue;
        if (descriptor.start % page_size || descriptor.start >= boot::physical_limit ||
            descriptor.pages > (boot::physical_limit - descriptor.start) / page_size)
            return false;
        const auto first = max(0x100000, descriptor.start);
        const auto end = descriptor.start + descriptor.pages * page_size;
        if (end <= first)
            continue;
        if (count && ranges[count - 1].start > first)
            ordered = false;
        ranges[count++] = {first, end - first};
    }
    if (!ordered)
        order(ranges, count);
    return count != 0;
}
} // namespace efi
