#pragma once
#include <xc/memory.hpp>
#include <xc/result.hpp>
#include <xc/units.hpp>
#include <utility>

namespace supervision {
using namespace xc;

struct Child {
    static constexpr u32 application = units::capacity;
    u32 pid{}, image{}, unit{application};

    bool ordinary() const { return unit == application; }
};

// One bit per supervisor entry. Full PIDs are opaque. A recycled kernel
// slot can coexist with the prior PID until its exit event is consumed.
class Children {
    static constexpr u32 slots = 64;
    Child children_[slots]{};
    u64 live_{}, displaced_{};

    Status insert(Child child) {
        if (!child.pid || find(child.pid))
            return Status::conflict;
        if (live_ == ~u64{})
            return Status::limit;
        auto i = child.pid % slots;
        if (children_[i].pid) {
            i = __builtin_ctzll(~live_);
            displaced_ |= 1ull << i;
        }
        children_[i] = child;
        live_ |= 1ull << i;
        return Status::ok;
    }

  public:
    Children() = default;
    Children(const Children &) = delete;
    Children &operator=(const Children &) = delete;

    bool empty() const { return !live_; }

    const Child *find(u64 pid) const {
        if (!pid)
            return nullptr;
        const auto &home = children_[pid % slots];
        if (home.pid == pid)
            return &home;
        for (auto bits = displaced_; bits; bits &= bits - 1) {
            const auto &child = children_[__builtin_ctzll(bits)];
            if (child.pid == pid)
                return &child;
        }
        return nullptr;
    }

    const Child *next(u64 &cursor) const {
        if (cursor >= slots)
            return nullptr;
        const auto remaining = live_ & (~u64{} << cursor);
        if (!remaining)
            return nullptr;
        const auto slot = __builtin_ctzll(remaining);
        cursor = slot + 1;
        return &children_[slot];
    }

    // No event dispatch inside start. Reserve capacity before launching
    // and publish the child only once the kernel has returned its PID.
    template <class Start> [[nodiscard]] Result<u32> launch(u32 image, u32 unit, Start start) {
        if (live_ == ~u64{})
            return std::unexpected(Status::limit);
        auto pid = start();
        if (!pid)
            return std::unexpected(pid.error());
        if (const auto rc = insert({*pid, image, unit}); rc != Status::ok)
            return std::unexpected(rc);
        return pid;
    }

    [[nodiscard]] Status forked(u32 pid, u32 image) { return insert({pid, image}); }

    [[nodiscard]] Child remove(u32 pid) {
        const auto *entry = find(pid);
        if (!entry)
            return {};
        const auto i = entry - children_;
        live_ &= ~(1ull << i);
        displaced_ &= ~(1ull << i);
        return std::exchange(children_[i], {});
    }
};
} // namespace supervision
