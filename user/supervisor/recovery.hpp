#pragma once
#include "foreground.hpp"
#include "lifecycle.hpp"
#include "client/discovery.hpp"
#include "protocol/custody.hpp"
#include <xc/events.hpp>
#include <xc/objects.hpp>

namespace supervision {
using namespace services;

// The manager is the only reader and writer of the checkpoint. init
// just retains the handle. No pointers, queue positions or reply tokens
// from an earlier address space appear in this region.
class Recovery {
    struct Header {
        u64 unit_head{}, job_head{}, shutdown{};
        History<Job> job;
    };

    static_assert(sizeof(Header) % alignof(History<UnitState>) == 0);

    Mapping state_;
    UniqueHandle deposit_;
    u64 root_{};

    custody::Delivery &page() const { return *state_.data<custody::Delivery>(); }

    Header &header() const { return *reinterpret_cast<Header *>(state_.data() + page_size); }

    History<UnitState> *rows() const {
        return reinterpret_cast<History<UnitState> *>(state_.data() + page_size + sizeof(Header));
    }

    Message query(custody::Op op) const {
        auto m = message(op);
        m.args[0] = page().cursor();
        return m;
    }

  public:
    [[nodiscard]] bool open(u32 count) {
        const auto size = page_size + align_up(sizeof(Header) + count * sizeof(History<UnitState>));
        // The mapping pins the object. Only the first manager needs a
        // handle after open(), to deposit the new checkpoint in init.
        UniqueHandle inherited{service(Slot::recovery)};
        auto handle = inherited.get();
        if (!handle) {
            auto region = create_memory(size / page_size);
            if (!region)
                return false;
            deposit_ = std::move(*region);
            handle = deposit_.get();
        }
        auto mapping = Mapping::map(handle, true);
        if (!mapping || mapping->size() != size)
            return false;
        state_ = std::move(*mapping);
        if (deposit_) {
            ::new (state_.data()) custody::Delivery{};
            ::new (state_.data() + page_size) Header{};
            for (u32 i = 0; i < count; ++i)
                ::new (rows() + i) History<UnitState>{};
        }
        return true;
    }

    Journal<UnitState> units() { return {header().unit_head, rows()}; }

    Journal<Job> jobs() { return {header().job_head, &header().job}; }

    bool shutting_down() const { return __atomic_load_n(&header().shutdown, __ATOMIC_ACQUIRE); }

    void shutdown() { __atomic_store_n(&header().shutdown, 1, __ATOMIC_RELEASE); }

    u64 root() const { return root_; }

    static Handle port() { return service(Slot::custody); }

    // Only the unpublished startup phase uses exclusive calls. Live
    // supervision exchanges coalesced notifications on the existing CQ.
    [[nodiscard]] bool census(auto adopt) {
        u64 next{};
        do {
            auto m = query(custody::Op::census);
            m.args[1] = next;
            const auto result = request(port(), m, deposit_.get(), Rights::memory_all);
            custody::Census page;
            if (result.status != Status::ok || !page.decode(result.message))
                return false;
            deposit_.reset();
            root_ = result.message.args[1];
            for (usize i = 0; i < page.count; ++i)
                if (!adopt(page.items[i]))
                    return false;
            next = result.message.args[0];
        } while (next);
        return true;
    }

    [[nodiscard]] bool apply(auto consume) {
        auto &window = page();
        const auto end = window.limit();
        auto sequence = window.cursor();
        if (end < sequence || end - sequence > custody::Delivery::capacity)
            return false;
        for (usize i = 0; sequence < end; ++i) {
            consume(window.items[i]);
            // Recovery can repeat an exact PID exit if the manager died
            // after committing its effect but before this prefix store.
            window.commit(++sequence);
        }
        return true;
    }

    [[nodiscard]] bool drain(auto consume) {
        for (;;) {
            const auto result = request(port(), query(custody::Op::drain));
            if (result.status != Status::ok)
                return false;
            if (!result.message.args[0])
                return true;
            if (!apply(consume))
                return false;
        }
    }

    [[nodiscard]] bool receive(auto consume) {
        return apply(consume) && detail::invoke(abi::Call::notify, root_, custody::advanced,
                                                environment().authority.value) == 0;
    }
};
} // namespace supervision
