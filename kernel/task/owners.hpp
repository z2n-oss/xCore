#pragma once
#include "limits.hpp"
#include <xc/base.hpp>

namespace kernel {
using namespace xc;
struct Process;

// Process storage is permanent. A slot names an exclusion domain across
// all generations. It does not grant access to a particular generation.
class Owners {
    u32 bits_{};

    constexpr explicit Owners(u32 bits) : bits_(bits) {}

  public:
    constexpr Owners() = default;
    explicit Owners(const Process &process);

    static_assert(max_processes == 32);

    static constexpr Owners all() { return Owners{~u32{}}; }

    static constexpr Owners slot(unsigned index) { return Owners{1u << index}; }

    constexpr u32 bits() const { return bits_; }

    constexpr bool contains(Owners other) const { return !(other.bits_ & ~bits_); }

    constexpr Owners &operator|=(Owners other) {
        bits_ |= other.bits_;
        return *this;
    }

    friend constexpr Owners operator|(Owners a, Owners b) { return a |= b; }
};

// One non-preemptible participant per CPU. A single ordered writer
// excludes only the owners it covers. Participants sharing owners still
// need the corresponding queue, handle or wait-object claims.
template <unsigned N> class Admission {
    struct alignas(64) Row {
        u32 bits{};
    };

    alignas(64) u32 closed_{};
    Row rows_[N]{};

  public:
    class [[nodiscard]] Participant {
        Admission &domain_;
        Row &row_;
        Owners held_;

        bool publish(Owners next) {
            if (__atomic_load_n(&domain_.closed_, __ATOMIC_RELAXED) & next.bits())
                return false;
            // Publication and closure are totally ordered. The reader
            // sees the closing bits or the writer sees the active row.
            __atomic_store_n(&row_.bits, next.bits(), __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&domain_.closed_, __ATOMIC_SEQ_CST) & next.bits()) {
                __atomic_store_n(&row_.bits, held_.bits(), __ATOMIC_RELEASE);
                return false;
            }
            held_ = next;
            return true;
        }

      public:
        Participant(Admission &domain, unsigned cpu, Owners owners)
            : domain_(domain), row_(domain.rows_[cpu]) {
            (void)publish(owners);
        }

        Participant(const Participant &) = delete;
        Participant &operator=(const Participant &) = delete;

        ~Participant() {
            if (held_.bits())
                __atomic_store_n(&row_.bits, 0, __ATOMIC_RELEASE);
        }

        explicit operator bool() const { return held_.bits() != 0; }

        bool contains(Owners owners) const { return held_.contains(owners); }

        // Refusal preserves the old publication. Release the claims and
        // leave admission before retrying or falling back to a writer.
        [[nodiscard]] bool extend(Owners more) { return contains(more) || publish(held_ | more); }
    };

    template <class F> void close(Owners next, Owners previous, F wait) {
        const auto added = next.bits() & ~previous.bits();
        if (!added)
            return;
        __atomic_store_n(&closed_, next.bits(), __ATOMIC_SEQ_CST);
        for (auto &row : rows_) {
            bool first = true;
            while (__atomic_load_n(&row.bits, __ATOMIC_SEQ_CST) & added) {
                wait(first);
                first = false;
            }
        }
    }

    [[nodiscard]] bool try_close(Owners owners) {
        if (!owners.bits())
            return true;
        __atomic_store_n(&closed_, owners.bits(), __ATOMIC_SEQ_CST);
        for (auto &row : rows_) {
            if (__atomic_load_n(&row.bits, __ATOMIC_SEQ_CST) & owners.bits()) {
                open();
                return false;
            }
        }
        return true;
    }

    void open() { __atomic_store_n(&closed_, 0, __ATOMIC_RELEASE); }
};
} // namespace kernel
