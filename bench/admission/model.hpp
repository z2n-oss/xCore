#pragma once
#include "sync.hpp"
#include <atomic>
#include <bit>
#include <cassert>
#include <cstdint>

namespace admission {
using Targets = std::uint32_t;
constexpr unsigned cpus = 8, slots = 32;
enum class Layout { global, mask, rows };
enum class Delay { ticket, reader };
enum class Access { borrowed, ordered };

constexpr Targets slot(unsigned i) {
    assert(i < slots);
    return Targets{1} << i;
}

constexpr void each(Targets targets, auto visit) {
    for (; targets; targets &= targets - 1)
        visit(unsigned(std::countr_zero(targets)));
}

struct NoWaitHook {
    void operator()(Delay) const {}
};

// One non-nested borrower per CPU. Payload mutation by concurrent
// borrowers still needs independent exclusion or single-writer fields.
template <Layout layout> class Domain {
    static constexpr bool rows = layout == Layout::rows;
    static constexpr bool global = layout == Layout::global;

    struct Gate {
        alignas(64) kernel::TicketLock ticket{kernel::contention::Group::scheduler};
        alignas(64) std::atomic<Targets> closed{};
    } gates_[global ? 1 : slots];

    struct alignas(64) Cell {
        std::atomic<Targets> active{};
    } cells_[rows ? slots : 1][cpus];

    static Targets normalize(Targets targets) { return global ? 1 : targets; }

    template <std::memory_order order> bool closed(Targets targets) const {
        for (; targets; targets &= targets - 1)
            if (gates_[std::countr_zero(targets)].closed.load(order))
                return true;
        return false;
    }

    // Each change only adds or only removes bits. A superset publication
    // and its rollback both keep every original bit continuously visible.
    template <std::memory_order order> void publish(unsigned cpu, Targets old, Targets next) {
        if constexpr (rows) {
            each(old ^ next,
                 [&](unsigned i) { cells_[i][cpu].active.store(bool(next & slot(i)), order); });
        } else {
            cells_[0][cpu].active.store(next, order);
        }
    }

  public:
    class [[nodiscard]] Borrow {
        Domain &domain_;
        unsigned cpu_;
        Targets held_{};

        bool add(Targets requested, auto after_publish) noexcept {
            const auto added = normalize(requested) & ~held_;
            if (!added)
                return true;
            if (domain_.closed<std::memory_order_relaxed>(added))
                return false;
            const auto next = held_ | added;
            domain_.publish<std::memory_order_seq_cst>(cpu_, held_, next);
            after_publish();
            if (domain_.closed<std::memory_order_seq_cst>(added)) {
                domain_.publish<std::memory_order_release>(cpu_, next, held_);
                return false;
            }
            held_ = next;
            return true;
        }

      public:
        Borrow(Domain &domain, unsigned cpu, Targets targets) noexcept
            : domain_(domain), cpu_(cpu) {
            assert(cpu < cpus && targets);
            add(targets, [] {});
        }

        Borrow(const Borrow &) = delete;
        Borrow &operator=(const Borrow &) = delete;

        ~Borrow() {
            if (held_)
                domain_.publish<std::memory_order_release>(cpu_, held_, 0);
        }

        explicit operator bool() const { return held_ != 0; }

        // The hook only forces a scheduling point in the race model.
        template <class Hook = decltype([] {})>
        [[nodiscard]] bool extend(Targets targets, Hook after_publish = {}) noexcept {
            return held_ && add(targets, after_publish);
        }
    };

    class [[nodiscard]] Writer {
        Domain &domain_;
        Targets targets_;

      public:
        template <class Hook = NoWaitHook>
        Writer(Domain &domain, Targets targets, Hook stalled = {}) noexcept
            : domain_(domain), targets_(normalize(targets)) {
            assert(targets);
            // Reserve every ticket in slot order before closing any gate.
            each(targets_, [&](unsigned i) {
                domain.gates_[i].ticket.lock([&] { stalled(Delay::ticket); });
            });
            each(targets_, [&](unsigned i) {
                domain.gates_[i].closed.store(true, std::memory_order_seq_cst);
            });
            each(rows ? targets_ : 1, [&](unsigned row) {
                for (auto &cell : domain.cells_[row])
                    while (cell.active.load(std::memory_order_seq_cst) & (rows ? 1 : targets_)) {
                        stalled(Delay::reader);
                        kernel::arch::relax();
                    }
            });
        }

        Writer(const Writer &) = delete;
        Writer &operator=(const Writer &) = delete;

        ~Writer() {
            each(targets_, [&](unsigned i) {
                domain_.gates_[i].closed.store(false, std::memory_order_release);
            });
            each(targets_, [&](unsigned i) { domain_.gates_[i].ticket.unlock(); });
        }
    };
};

struct Attempts {
    unsigned denied{}, rejected{};
    bool fallback{};
};

// Simulate one transaction. An extension failure ends the entire attempt.
// The fallback cannot own a borrow when joining a writer queue.
template <Layout layout, class Commit, class Hook = NoWaitHook>
Attempts read(Domain<layout> &domain, unsigned cpu, Targets known, Targets discovered,
              unsigned attempts, Commit commit, Hook stalled = {}) {
    Attempts result;
    for (unsigned i = 0; i < attempts; ++i) {
        if (i)
            kernel::arch::relax();
        typename Domain<layout>::Borrow borrow(domain, cpu, known);
        if (!borrow)
            ++result.denied;
        else if (discovered && !borrow.extend(discovered))
            ++result.rejected;
        else {
            commit(Access::borrowed);
            return result;
        }
    }
    result.fallback = true;
    typename Domain<layout>::Writer writer(domain, known | discovered, stalled);
    commit(Access::ordered);
    return result;
}

void verify(unsigned rounds);
} // namespace admission
