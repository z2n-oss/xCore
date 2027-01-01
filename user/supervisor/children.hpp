#pragma once
#include "process/index.hpp"

namespace supervision {
using namespace xc;

struct Child {
    static constexpr u32 application = ~u32{};
    u64 pid{};
    u32 image{}, unit{application};

    bool ordinary() const { return unit == application; }
};

class Children {
    ProcessIndex<Child> members_;
    usize applications_{}, limit_;

  public:
    explicit Children(usize limit = 0) : limit_(limit) {}

    bool empty() const { return members_.empty(); }

    const Child *find(u64 pid) const { return members_.find(pid); }

    const Child *next(u64 &cursor) const { return members_.next(cursor); }

    [[nodiscard]] Result<u64> launch(u32 image, u32 unit, auto start) {
        if (unit == Child::application && limit_ && applications_ >= limit_)
            return std::unexpected(Status::limit);
        auto result = members_.insert({0, image, unit}, start);
        if (result && unit == Child::application)
            ++applications_;
        return result;
    }

    // A committed birth already paid admission, including when a
    // recovered application is at its quota.
    [[nodiscard]] bool adopt(Child existing) {
        auto result = members_.insert(existing, [&]() -> Result<u64> { return existing.pid; });
        if (result && existing.ordinary())
            ++applications_;
        return result.has_value();
    }

    [[nodiscard]] Status forked(u64 pid, u32 image) {
        const auto result =
            launch(image, Child::application, [pid]() -> Result<u64> { return pid; });
        if (result)
            return Status::ok;
        // A repeated birth still names the tracked process under pressure.
        return find(pid) ? Status::conflict : result.error();
    }

    [[nodiscard]] Child remove(u64 pid) {
        auto child = members_.remove(pid);
        if (child.pid && child.ordinary())
            --applications_;
        return child;
    }
};
} // namespace supervision
