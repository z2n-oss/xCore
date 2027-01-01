#pragma once
#include "bench/affinity.hpp"
#include "client/console.hpp"
#include <xc/deadline.hpp>

namespace affinity_test {
using namespace services;
using benchmark::pinned;

bool post(u32 &event) {
    __atomic_store_n(&event, 1, __ATOMIC_RELEASE);
    return wake_word(event) >= 0;
}

bool await(u32 &event) {
    const auto limit = Deadline::after(5000);
    while (!__atomic_load_n(&event, __ATOMIC_ACQUIRE)) {
        const auto remaining = limit.remaining();
        if (!remaining)
            return false;
        const auto rc = wait_word(event, 0, remaining);
        if (rc != Status::ok && rc != Status::conflict)
            return false;
    }
    return true;
}

// The parent inspects the inherited set before moving this worker.
// Both waits have a deadline, including the exit path on failure.
struct Peer {
    const benchmark::Affinity &inherited;
    u32 low, high;
    u32 destination{}, entered{}, resume{}, racing{}, complete{};

    // Both writers may win. The final assignment and both views of the
    // mask must agree once the peer has processed its pending changes.
    bool alternate(u64 tid = 0) const {
        for (unsigned i = 0; i < 64; ++i) {
            const auto target = bool(i % 2) == bool(tid) ? high : low;
            if (pin_cpu(target, tid) != Status::ok)
                return false;
        }
        return true;
    }

    static i32 run(void *arg) {
        auto &peer = *static_cast<Peer *>(arg);
        const auto initial = cpu();
        const bool valid =
            (initial == peer.low || initial == peer.high) && peer.inherited.current();
        peer.destination = initial == peer.low ? peer.high : peer.low;
        if (!post(peer.entered) || !await(peer.resume))
            return 1;
        yield();
        if (!valid || !pinned(peer.destination))
            return 2;
        if (!post(peer.racing) || !peer.alternate() || !await(peer.complete))
            return 3;
        yield();
        const auto actual = detail::invoke(abi::Call::core);
        return (actual == peer.low || actual == peer.high) && pinned(u32(actual)) ? 0 : 4;
    }
};

bool migrate(Peer &peer, const u64 *words, u32 count, u64 stale) {
    Thread worker;
    if (worker.start(Peer::run, &peer) != Status::ok)
        return false;
    const auto tid = worker.id();
    bool valid = await(peer.entered) && tid != stale;
    for (u32 i = 0; valid && i < count; ++i)
        valid = affinity_word(i, tid) == words[i];
    if (valid && cpu_count() >= 64)
        valid = set_affinity(~u64{}, tid) == Status::ok && affinity(tid) == ~u64{};
    valid = valid && affinity(stale) == std::unexpected(Status::invalid) &&
            pin_cpu(peer.destination, tid) == Status::ok &&
            pin_cpu(peer.low, stale) == Status::invalid;
    if (!post(peer.resume) || !valid || !await(peer.racing) || !peer.alternate(tid))
        valid = false;
    if (!post(peer.complete))
        valid = false;
    const auto status = worker.join();
    return valid && status && !*status && affinity(tid) == std::unexpected(Status::invalid) &&
           pin_cpu(peer.low, tid) == Status::invalid;
}

bool fork_inherits(const Peer &peer) {
    auto child = fork_process();
    if (!child)
        return false;
    if (!*child) {
        const auto initial = cpu();
        const bool inherited =
            (initial == peer.low || initial == peer.high) && peer.inherited.current();
        exit_process(inherited && pin_cpu(peer.low) == Status::ok && pinned(peer.low) ? 0 : 1);
    }
    const auto result = wait_process(*child);
    return result && result->vector == -1 && !result->code && peer.inherited.current();
}

const char *exercise(u32 cpus) {
    const auto high = cpus - 1;
    const auto count = benchmark::affinity_words(cpus);
    const auto before = cpu_statistics(high);
    if (!before || statistics().cpus != cpus ||
        cpu_statistics(cpus) != std::unexpected(Status::invalid))
        return "statistics";
    if (pin_cpu(8) != Status::ok || !pinned(8))
        return "cpu8";
    if (cpus >= 64 &&
        (set_affinity(1ull << 63) != Status::ok || !pinned(63) || affinity() != 1ull << 63))
        return "sign bit";
    if (cpus >= 64 && (set_affinity(~u64{}) != Status::ok || affinity() != ~u64{} ||
                       affinity(thread_id()) != ~u64{}))
        return "full word";
    if (cpus > 64 && (pin_cpu(64) != Status::ok || !pinned(64) || affinity() != 0))
        return "second word";
    if (pin_cpu(high) != Status::ok || !pinned(high))
        return "last CPU";
    const benchmark::Affinity isolated;
    if (!isolated || pin_cpu(0) != Status::ok || isolated.apply() != Status::ok || !pinned(high))
        return "restore single CPU";

    // Invalid requests must leave the current affinity intact. Supply
    // real storage for the extra word to isolate length validation.
    benchmark::Array<u64> words(count + 1);
    if (!words)
        return "storage";
    if (pin_cpu(cpus) != Status::invalid ||
        set_affinity_words(words.data(), count) != Status::invalid || !pinned(high))
        return "empty or offline";
    words[0] = 1;
    if (set_affinity_words(words.data(), 0) != Status::invalid ||
        (count > 1 && set_affinity_words(words.data(), count - 1) != Status::invalid) ||
        set_affinity_words(words.data(), count + 1) != Status::invalid || !pinned(high))
        return "length";
    if (cpus % 64) {
        words[count - 1] |= 1ull << (cpus % 64);
        if (set_affinity_words(words.data(), count) != Status::invalid || !pinned(high))
            return "padding";
        words[count - 1] = 0;
    }

    auto check = [](void *arg) -> i32 { return pinned(*static_cast<u32 *>(arg)) ? 0 : 1; };
    auto target = high;
    Thread first;
    if (first.start_on(check, &target, cpus) != Status::invalid ||
        first.start_on(check, &target, high) != Status::ok)
        return "start_on";
    const auto stale = first.id();
    const auto result = first.join();
    if (!result || *result)
        return "pinned worker";

    const u32 low = cpus > 64 ? 63 : 0;
    words[0] = 1ull << low;
    words[high / 64] |= 1ull << (high % 64);
    if (set_affinity_words(words.data(), count) != Status::ok)
        return "set words";
    for (u32 i = 0; i < count; ++i)
        if (affinity_word(i) != words[i])
            return "read words";

    const benchmark::Affinity pair;
    Peer peer{pair, low, high};
    if (!pair || !migrate(peer, words.data(), count, stale) || !pair.current())
        return "inherit or migrate";
    if (!fork_inherits(peer))
        return "fork";
    const auto after = cpu_statistics(high);
    if (!after || after->switches <= before->switches || after->timer_irqs < before->timer_irqs)
        return "CPU counters";
    return nullptr;
}

int run() {
    const auto cpus = cpu_count();
    if (cpus <= 8) {
        line("AFFINITY SKIP requires at least 9 CPUs");
        return 0;
    }
    const benchmark::Affinity original;
    const char *stage = "capture";
    if (original) {
        ScopeExit restore{[&] {
            if (original.apply() != Status::ok || !original.current())
                stage = "restore";
        }};
        stage = exercise(cpus);
    }
    Text<128> output;
    if (stage) {
        line(output.append("AFFINITY FAIL stage=").append(stage).c_str());
        return 1;
    }
    line(output.append("AFFINITY PASS cpus=")
             .decimal(cpus)
             .append(" words=")
             .decimal(benchmark::affinity_words(cpus))
             .append(" bit63=")
             .decimal(cpus >= 64)
             .append(" cross_word=")
             .decimal(cpus > 64)
             .c_str());
    return 0;
}
} // namespace affinity_test
