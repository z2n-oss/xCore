#pragma once
#include <xc/result.hpp>

namespace kernel {
using namespace xc;

// Revisions identify immutable user-space records. A boot never recycles a
// number, even if an issuer dies before it can publish a record. Missing
// records must fail closed. Only an authorized reservation updates this counter.
class SubjectSequence {
    u64 issued_;

  public:
    static constexpr unsigned bits = 62;
    static constexpr u64 last = (u64{1} << bits) - 1;

    constexpr explicit SubjectSequence(u64 issued = 0) : issued_(issued) {}

    SubjectSequence(const SubjectSequence &) = delete;
    SubjectSequence &operator=(const SubjectSequence &) = delete;

    [[nodiscard]] Result<Subject> issue() {
        auto before = __atomic_load_n(&issued_, __ATOMIC_RELAXED);
        while (before < last) {
            if (__atomic_compare_exchange_n(&issued_, &before, before + 1, false, __ATOMIC_RELAXED,
                                            __ATOMIC_RELAXED))
                return Subject{before + 1};
        }
        return std::unexpected(Status::limit);
    }
};

// Internal credit metadata. A delivery can spend its consent once.
// The subject remains readable for the rest of the request lifetime.
class Admission {
    abi::Consent consent_ : 2;
    u64 revision_ : SubjectSequence::bits;

  public:
    Admission() = default;

    constexpr Admission(Subject subject, abi::Consent consent)
        : consent_(consent), revision_(subject.revision) {}

    constexpr Subject subject() const { return {revision_}; }

    [[nodiscard]] constexpr Status check(abi::Consent action, Subject current) const {
        if (action == abi::Consent::none || action != consent_)
            return Status::denied;
        return current == subject() ? Status::ok : Status::conflict;
    }

    constexpr void consume() { consent_ = abi::Consent::none; }
};

static_assert(sizeof(Admission) == sizeof(u64));
static_assert(u32(abi::Consent::issue) < 4);
} // namespace kernel
