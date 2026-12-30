#include "trace.hpp"
#include "vm.hpp"
#include "log.hpp"

namespace kernel::vm {
struct Region::Chunk {
    static constexpr usize capacity = page_size / sizeof(u64) - 2;
    Chunk *next;
    u64 index;
    u64 frames[capacity];
};

static_assert(sizeof(Region::Chunk) == page_size);

namespace {
using Regions = Pool<Region>;
usize objects;
} // namespace

RegionRef Region::create(u64 bytes) {
    auto object = Regions::take();
    if (!object)
        return {};
    object->length = bytes;
    ++objects;
    return RegionRef(object.release());
}

usize Region::count() {
    return objects;
}

void Region::retain() {
    ++refs;
}

void Region::drop() {
    if (!refs)
        panic("region reference underflow");
    if (--refs)
        return;
    while (chunks) {
        auto *chunk = chunks;
        chunks = chunk->next;
        for (auto pa : chunk->frames)
            if (pa)
                release(pa);
        release(reinterpret_cast<u64>(chunk) - boot::direct_base);
    }
    --objects;
    Regions::put(this);
}

u64 Region::frame(u64 offset, bool allow_allocation) {
    trace::record(trace::Op::page, 0, offset / page_size, length / page_size);
    if (offset >= length)
        return 0;
    auto **link = &chunks;
    const auto page = offset / page_size;
    const auto index = page / Chunk::capacity;
    while (*link && (*link)->index < index)
        link = &(*link)->next;
    if (!*link || (*link)->index != index) {
        if (!allow_allocation)
            return 0;
        const auto pa = allocate();
        if (!pa)
            return 0;
        auto *chunk = direct<Chunk>(pa);
        chunk->index = index;
        chunk->next = *link;
        *link = chunk;
    }
    auto &frame = (*link)->frames[page % Chunk::capacity];
    if (!frame && allow_allocation)
        frame = allocate();
    return frame;
}
} // namespace kernel::vm
