#include "tables.hpp"
#include "arch/x86_64/platform.hpp"

namespace kernel::vm {
namespace {
// The writer and the readers pay for each INVLPG. A full reload also
// evicts unrelated translations. See the KVM permission-range sweep.
constexpr usize local_limit = 4;
static_assert(local_limit < page_size);

void invalidate_local(u64 first, unsigned pages) {
    if (!pages)
        arch::flush_root();
    for (unsigned i = 0; i < pages; ++i)
        arch::invalidate(first + i * page_size);
}
} // namespace

void Residency::service(unsigned cpu) {
    request_.service(cpu, invalidate_local);
}

unsigned Residency::issue(u64 address, usize pages) {
    advance();
    if (pages > local_limit)
        pages = 0;
    const auto issued =
        request_.publish(arch::cpu(), address, pages, [](u64 targets, unsigned base) {
            return arch::notify_peers(targets, arch::tlb_vector, base);
        });
    if (issued.targets) {
        auto &events = counters.local();
        events.batches.add();
        events.ipis.add(issued.ipis);
        events.targets.add(issued.targets);
        if (!pages)
            events.full.add();
    }
    if (issued.local)
        invalidate_local(address, unsigned(pages));
    return issued.targets;
}

void Residency::finish(unsigned targets) {
    const auto departed = request_.finish(arch::relax);
    auto &events = counters.local();
    events.acknowledged.add(targets - departed);
    events.departures.add(departed);
}

void Residency::replace(u64 va, u64 &translation, u64 value) {
    constexpr auto addresses = 0x000ffffffffff000ull;
    // Do not expose a writable COW copy while another CPU could still
    // read the old frame. Fault handlers wait for the owning VM lock.
    const bool changing =
        value && ((value ^ translation) & addresses) && request_.readers(arch::cpu());
    translation = changing ? 0 : value;
    invalidate(align_down(va), 1);
    if (changing)
        translation = value;
}
} // namespace kernel::vm
