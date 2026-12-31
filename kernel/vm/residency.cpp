#include "tables.hpp"
#include "arch/x86_64/platform.hpp"

namespace kernel::vm {
namespace {
static_assert(arch::max_cpus <= Shootdown::max_cpus);
// The writer and the readers pay for each INVLPG. A full reload also
// evicts unrelated translations. See the KVM permission-range sweep.
constexpr usize local_limit = 4;
static_assert(local_limit <= Shootdown::max_pages);

void invalidate(u64 first, unsigned pages) {
    if (!pages)
        arch::flush_root();
    for (unsigned i = 0; i < pages; ++i)
        arch::invalidate(first + i * page_size);
}
} // namespace

void Residency::service(unsigned cpu) {
    request_.service(cpu, invalidate);
}

bool Residency::issue(u64 address, usize pages) {
    advance();
    const auto active = readers();
    if (!active)
        return false;
    if (pages > local_limit)
        pages = 0;
    const auto local = 1u << arch::cpu();
    const auto targets = active & ~local;
    if (targets) {
        targets_ = targets;
        request_.publish(targets, address, pages);
        const auto ipis = arch::notify_peers(targets, arch::tlb_vector);
        auto &events = counters.local();
        events.batches.add();
        events.ipis.add(ipis);
        events.targets.add(__builtin_popcount(targets));
        if (!pages)
            events.full.add();
    }
    if (active & local)
        invalidate(address, unsigned(pages));
    return targets != 0;
}

void Residency::finish() {
    while (request_.outstanding(readers()))
        arch::relax();
    const auto departed = request_.pending();
    request_.clear();
    auto &events = counters.local();
    events.acknowledged.add(__builtin_popcount(targets_ & ~departed));
    events.departures.add(__builtin_popcount(departed));
}

void Residency::replace(u64 va, u64 &translation, u64 value) {
    constexpr auto addresses = 0x000ffffffffff000ull;
    // Do not expose a writable COW copy while another CPU could still
    // read the old frame. Fault handlers wait for the owning VM lock.
    const bool changing =
        value && ((value ^ translation) & addresses) && (readers() & ~(1u << arch::cpu()));
    translation = changing ? 0 : value;
    if (issue(align_down(va), 1))
        finish();
    if (changing)
        translation = value;
}
} // namespace kernel::vm
