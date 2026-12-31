#pragma once
#include "frames.hpp"

namespace kernel::vm {
// One word per 64 logical CPUs. The inline word is enough on small
// machines. A tail holds the next cache line and indexes any remaining
// pages directly. Its shape is immutable while readers can reach it.
template <class T> class CpuWords {
    static constexpr unsigned per_page = page_size / sizeof(T);
    static constexpr unsigned max_words = cpu_id_count / 64;
    static constexpr unsigned local = (64 - sizeof(usize)) / sizeof(T);
    static_assert(64 % sizeof(T) == 0 && local && std::is_trivially_destructible_v<T>);

    struct Tail {
        u16 size{};
        T words[local]{};
        OwnedFrame pages[(max_words - 1 - local + per_page - 1) / per_page]{};

        T &at(unsigned index) {
            if (index < local)
                return words[index];
            index -= local;
            return direct<T>(pages[index / per_page].get())[index % per_page];
        }
    };

    using Tails = Pool<Tail>;
    T first_{};
    Tails::Item tail_;

  public:
    static constexpr unsigned count(unsigned cpus) { return cpus / 64 + (cpus % 64 != 0); }

    static void initialize(unsigned cpus) {
        if (cpus > 64)
            Tails::initialize(cpus);
    }

    [[nodiscard]] bool prepare(unsigned cpus) {
        if (!cpus || cpus > cpu_id_count || tail_)
            return false;
        const auto n = count(cpus);
        if (n == 1)
            return true;
        auto tail = Tails::take();
        if (!tail)
            return false;
        tail->size = n;
        for (unsigned i = 1 + local; i < n; i += per_page) {
            auto &frame = tail->pages[(i - 1 - local) / per_page];
            frame.reset(allocate());
            if (!frame)
                return false;
            ::new (direct(frame.get())) T[per_page]{};
        }
        tail_.reset(tail.release());
        return true;
    }

    void reset() {
        tail_.reset();
        first_ = {};
    }

    unsigned size() const { return tail_ ? tail_->size : 1; }

    T &operator[](unsigned index) { return index ? tail_->at(index - 1) : first_; }

    const T &operator[](unsigned index) const { return index ? tail_->at(index - 1) : first_; }
};
} // namespace kernel::vm
