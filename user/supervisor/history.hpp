#pragma once
#include <xc/base.hpp>
#include <type_traits>

namespace supervision {
using namespace xc;

// One writer, followed by a replacement only after kernel teardown.
// The inactive copy may be torn. A release store selects a complete
// revision across every row touched by one operation.
template <class T> class History {
    static_assert(std::is_trivially_copyable_v<T>);
    T data_[2]{};
    u64 revision_[2]{};

    unsigned latest() const { return revision_[1] > revision_[0]; }

  public:
    // Roll back interrupted staging before the next revision can commit.
    const T &restore(u64 head) {
        for (auto &stamp : revision_)
            if (stamp > head)
                stamp = 0;
        return data_[latest()];
    }

    void stage(u64 head, const T &value) {
        const auto slot = latest();
        const auto target = revision_[slot] == head + 1 ? slot : slot ^ 1;
        data_[target] = value;
        revision_[target] = head + 1;
    }
};

template <class T> class Journal {
    u64 &head_;
    History<T> *rows_;
    u64 current_;
    bool staged_{};

  public:
    Journal(u64 &head, History<T> *rows)
        : head_(head), rows_(rows), current_(__atomic_load_n(&head, __ATOMIC_ACQUIRE)) {}

    bool populated() const { return current_ != 0; }

    const T &restore(u32 index) { return rows_[index].restore(current_); }

    void stage(u32 index, const T &value) {
        rows_[index].stage(current_, value);
        staged_ = true;
    }

    void commit() {
        if (staged_) {
            __atomic_store_n(&head_, ++current_, __ATOMIC_RELEASE);
            staged_ = false;
        }
    }
};
} // namespace supervision
