#pragma once
#include <xc/base.hpp>
#include <xc/ownership.hpp>

namespace kernel::index {
using namespace xc;

enum class FrameStep { credited, published, claimed, retired, scanning };

// Experimental counterpart to FrameMap. Only the leaf RMW transfers
// ownership. Higher levels are search hints and may be stale in either
// direction while another CPU changes a word. No CPU waits for it to finish.
template <unsigned Frames, unsigned Arenas, unsigned Band, bool Lazy = true, class Probe = void>
class AtomicFrameMap {
    static_assert(Frames && Arenas && Band && Frames % (Arenas * Band) == 0);
    static_assert(__atomic_always_lock_free(sizeof(u64), nullptr));

    static constexpr unsigned capacity = Frames / Arenas;
    static constexpr unsigned words = (capacity - 1) / 64 + 1;
    static constexpr unsigned groups = (words - 1) / 64 + 1;
    static constexpr unsigned roots = (groups - 1) / 64 + 1;

    static constexpr u64 bit(unsigned i) { return 1ull << (i % 64); }

    static void observe(FrameStep step) {
        if constexpr (requires { Probe::pause(step); })
            Probe::pause(step);
    }

    struct alignas(64) Arena {
        // Credit before publishing and debit after claiming. A zero count
        // always permits skipping the arena, even if an updater is paused.
        // The low bits have room for all frames and one credit per CPU.
        // The high bits distinguish turnover during a failed slow scan.
        static constexpr u64 generation = 1ull << 32;
        u64 state{};
        unsigned scans{};
        u64 root[roots]{};
        u64 summary[groups]{};
        u64 leaf[words]{};

        static u64 load(const u64 &word) { return __atomic_load_n(&word, __ATOMIC_SEQ_CST); }

        unsigned size() const { return min(unsigned(load(state)), capacity); }

        void publish(unsigned word) {
            const auto group = word / 64;
            __atomic_fetch_or(&summary[group], bit(word), __ATOMIC_SEQ_CST);
            __atomic_fetch_or(&root[group / 64], bit(group), __ATOMIC_SEQ_CST);
        }

        // A return can race each hint removal. Re-read the child after
        // clearing its parent. Either this check repairs the path or the
        // later publisher sees the missing hint and repairs it itself.
        void retire_group(unsigned group) {
            auto &parent = root[group / 64];
            __atomic_fetch_and(&parent, ~bit(group), __ATOMIC_SEQ_CST);
            if (load(summary[group]))
                __atomic_fetch_or(&parent, bit(group), __ATOMIC_SEQ_CST);
        }

        void retire(unsigned word) {
            const auto group = word / 64;
            __atomic_fetch_and(&summary[group], ~bit(word), __ATOMIC_SEQ_CST);
            observe(FrameStep::retired);
            if (load(leaf[word]))
                publish(word);
            else if (!load(summary[group]))
                retire_group(group);
        }

        void debit() { __atomic_fetch_add(&state, generation - 1, __ATOMIC_SEQ_CST); }

        bool give(unsigned index) {
            const auto word = index / 64;
            const auto group = word / 64;
            __atomic_fetch_add(&state, 1, __ATOMIC_SEQ_CST);
            observe(FrameStep::credited);
            if (__atomic_fetch_or(&leaf[word], bit(index), __ATOMIC_SEQ_CST) & bit(index)) {
                debit();
                return false;
            }
            observe(FrameStep::published);
            if (!(load(summary[group]) & bit(word)) || !(load(root[group / 64]) & bit(group)))
                publish(word);
            // Complete a publication that started before a slow scan.
            if (__atomic_load_n(&scans, __ATOMIC_SEQ_CST))
                __atomic_fetch_add(&state, generation, __ATOMIC_SEQ_CST);
            return true;
        }

        unsigned claim(unsigned word) {
            auto bits = load(leaf[word]);
            while (bits) {
                const auto next = bits & (bits - 1);
                if (__atomic_compare_exchange_n(&leaf[word], &bits, next, false, __ATOMIC_SEQ_CST,
                                                __ATOMIC_SEQ_CST)) {
                    observe(FrameStep::claimed);
                    debit();
                    if (!Lazy && !next)
                        retire(word);
                    return word * 64 + unsigned(__builtin_ctzll(bits));
                }
            }
            return capacity;
        }

        // A publisher or a repairing reader may have stopped with a
        // nonempty leaf hidden. Scan the real words before reporting a
        // miss. If a completed update crossed the scan, try again. A
        // stalled CPU holding a credit cannot force repeated retries.
        [[gnu::noinline]] unsigned scan() {
            __atomic_fetch_add(&scans, 1, __ATOMIC_SEQ_CST);
            ScopeExit done{[&] { __atomic_fetch_sub(&scans, 1, __ATOMIC_SEQ_CST); }};
            for (;;) {
                const auto before = load(state);
                if (!unsigned(before))
                    return capacity;
                for (unsigned word = 0; word < words; ++word) {
                    const auto index = claim(word);
                    if (index != capacity)
                        return index;
                    if (!word)
                        observe(FrameStep::scanning);
                }
                if (before == load(state))
                    return capacity;
            }
        }

        unsigned take() {
            for (unsigned i = 0; i < roots; ++i) {
                for (auto top = load(root[i]); top; top &= top - 1) {
                    const auto group = i * 64 + unsigned(__builtin_ctzll(top));
                    auto candidates = load(summary[group]);
                    if (!candidates)
                        retire_group(group);
                    for (; candidates; candidates &= candidates - 1) {
                        const auto word = group * 64 + unsigned(__builtin_ctzll(candidates));
                        const auto index = claim(word);
                        if (index != capacity)
                            return index;
                        retire(word);
                    }
                }
            }
            return size() ? scan() : capacity;
        }
    };

    Arena arenas_[Arenas]{};

  public:
    constexpr AtomicFrameMap() = default;
    AtomicFrameMap(const AtomicFrameMap &) = delete;
    AtomicFrameMap &operator=(const AtomicFrameMap &) = delete;

    [[nodiscard]] bool give(unsigned frame) {
        if (frame >= Frames)
            return false;
        auto &arena = arenas_[frame / Band % Arenas];
        return arena.give(frame / (Band * Arenas) * Band + frame % Band);
    }

    [[nodiscard]] unsigned take(unsigned preferred) {
        for (unsigned i = 0; i < Arenas; ++i) {
            const auto home = (preferred + i) % Arenas;
            auto &arena = arenas_[home];
            if (!arena.size())
                continue;
            const auto index = arena.take();
            if (index != capacity)
                return (index / Band * Arenas + home) * Band + index % Band;
        }
        return Frames;
    }

    // As with FrameMap, totals and exhaustion are sampled across arenas.
    // A watermark is a hint. The exact count is available at quiescence.
    usize size() const {
        usize total = 0;
        for (const auto &arena : arenas_)
            total += arena.size();
        return total;
    }

    bool under_pressure(unsigned preferred, usize reserve) const {
        return arenas_[preferred].size() <= reserve && size() <= reserve;
    }
};
} // namespace kernel::index
