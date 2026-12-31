#include "index/vacancies.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <numeric>
#include <random>
#include <string_view>
#include <vector>

namespace {
using namespace kernel;

void require(bool value) {
    if (!value)
        std::abort();
}

// All structures have the same high water mark. Build them from a
// snapshot so even a sparse container can start in its compact form.
class Hierarchy {
    std::vector<u64> levels_[6];
    unsigned top_{};

  public:
    explicit Hierarchy(unsigned count) {
        for (;;) {
            count = (count + 63) / 64;
            levels_[top_].resize(count);
            if (count == 1)
                break;
            ++top_;
        }
    }

    usize bytes() const {
        usize n = sizeof(*this);
        for (const auto &level : levels_)
            n += level.capacity() * sizeof(u64);
        return n;
    }

    unsigned first() const {
        unsigned index = 0;
        for (unsigned depth = top_;; --depth) {
            const auto word = levels_[depth][index];
            require(word != 0);
            index = 64 * index + std::countr_zero(word);
            if (!depth)
                break;
        }
        return index;
    }

    void erase(unsigned index) {
        for (unsigned level = 0;; ++level) {
            auto &word = levels_[level][index / 64];
            word &= ~(1ull << (index % 64));
            if (word || level == top_)
                break;
            index /= 64;
        }
    }

    unsigned take() {
        const auto slot = first();
        erase(slot);
        return slot;
    }

    void give(unsigned index) {
        for (unsigned level = 0;; ++level) {
            auto &word = levels_[level][index / 64];
            const auto old = word;
            word |= 1ull << (index % 64);
            require(old != word);
            if (old || level == top_)
                break;
            index /= 64;
        }
    }
};

// Split by high word. Represent low keys in order until their storage
// reaches the size of the bitmap. Keep a promoted block through churn.
// This measures array and bitmap containers, without a run encoding.
class Containers {
    static constexpr unsigned width = 1u << 16;
    using Bits = Slots<width, false>;

    struct Block {
        std::vector<u16> keys;
        std::unique_ptr<Bits> bits;
        unsigned count{};

        void give(u16 low) {
            if (!bits && count == width / 16) {
                bits = std::make_unique<Bits>();
                for (auto key : keys)
                    require(bits->give(key));
                std::vector<u16>().swap(keys);
            }
            if (bits)
                require(bits->give(low));
            else if (keys.empty() || low > keys.back())
                keys.push_back(low);
            else {
                auto it = std::lower_bound(keys.begin(), keys.end(), low);
                require(*it != low);
                keys.insert(it, low);
            }
            ++count;
        }

        unsigned take() {
            require(count != 0);
            --count;
            if (bits)
                return bits->take();
            auto key = keys.back();
            keys.pop_back();
            return key;
        }
    };

    std::vector<Block> blocks_;
    Hierarchy active_;

  public:
    explicit Containers(unsigned count)
        : blocks_((count + width - 1) / width), active_(blocks_.size()) {}

    usize bytes() const {
        usize n = sizeof(blocks_) + blocks_.capacity() * sizeof(Block) + active_.bytes();
        for (const auto &block : blocks_)
            n += block.bits ? sizeof(Bits) : block.keys.capacity() * sizeof(u16);
        return n;
    }

    void give(unsigned index) {
        const auto hi = index / width;
        auto &block = blocks_[hi];
        if (!block.count)
            active_.give(hi);
        block.give(u16(index));
    }

    unsigned take() {
        const auto hi = active_.first();
        auto &block = blocks_[hi];
        const auto index = block.take();
        if (!block.count)
            active_.erase(hi);
        return hi * width + index;
    }
};

template <unsigned Width> class Segments {
    struct Page {
        Slots<Width, false> vacant;
        Page *next{};
        unsigned base{};
    };

    std::vector<Page> pages_;
    index::Vacancies<Page, Width> available_;

  public:
    explicit Segments(unsigned count) : pages_((count + Width - 1) / Width) {
        for (unsigned i = 0; i < pages_.size(); ++i)
            pages_[i].base = i * Width;
    }

    usize bytes() const { return sizeof(*this) + pages_.capacity() * sizeof(Page); }

    void give(unsigned index) { require(available_.give(pages_[index / Width], index % Width)); }

    unsigned take() {
        auto *page = available_.first();
        require(page != nullptr);
        return page->base + available_.take(*page);
    }
};

struct Trace {
    std::vector<unsigned> live, vacant, moves;
    unsigned batch;

    Trace(unsigned total, unsigned holes, unsigned batch, unsigned seed)
        : live(total), batch(batch) {
        std::mt19937 rng(seed);
        std::iota(live.begin(), live.end(), 0);
        std::shuffle(live.begin(), live.end(), rng);
        vacant.assign(live.end() - holes, live.end());
        live.resize(total - holes);
        std::sort(vacant.begin(), vacant.end());
        // Within a burst, retire distinct objects before filling the holes.
        for (unsigned i = 0; i < 16384; i += batch) {
            const auto start = rng() % live.size();
            for (unsigned j = 0; j < batch; ++j)
                moves.push_back((start + j) % live.size());
        }
    }
};

template <class Index> void run(const char *name, const Trace &t, unsigned round) {
    auto live = t.live;
    const auto total = unsigned(live.size() + t.vacant.size());
    Index index(total);
    for (auto slot : t.vacant)
        index.give(slot);
    const auto before = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < t.moves.size(); i += t.batch) {
        for (unsigned j = 0; j < t.batch; ++j)
            index.give(live[t.moves[i + j]]);
        for (unsigned j = 0; j < t.batch; ++j)
            live[t.moves[i + j]] = index.take();
    }
    const auto elapsed =
        std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - before);
    const auto bytes = index.bytes();
    std::vector<bool> used(total);
    const auto visit = [&](unsigned slot) {
        require(slot < total && !used[slot]);
        used[slot] = true;
    };
    for (auto slot : live)
        visit(slot);
    for (usize i = 0; i < t.vacant.size(); ++i)
        visit(index.take());
    std::printf("%s,%u,%zu,%u,%u,%zu,%.3f\n", name, total, t.vacant.size(), t.batch, round, bytes,
                elapsed.count() / double(t.moves.size()));
}
} // namespace

int main(int argc, char **argv) {
    const bool validation = argc == 2 && std::string_view(argv[1]) == "--validation";
    if (argc != 1 && !validation)
        return 1;
    std::puts("index,slots,vacancies,batch,round,bytes,ns_per_return_and_take");
    using Trial = void (*)(const Trace &, unsigned);
    std::array<Trial, 4> trials{
        [](const Trace &t, unsigned r) { run<Hierarchy>("hierarchy", t, r); },
        [](const Trace &t, unsigned r) { run<Containers>("containers", t, r); },
        [](const Trace &t, unsigned r) { run<Segments<64>>("segments64", t, r); },
        [](const Trace &t, unsigned r) { run<Segments<128>>("segments128", t, r); }};
    auto measure = [&](unsigned slots, unsigned holes, unsigned burst) {
        for (unsigned round = 0; round < 8; ++round) {
            const Trace t(slots, holes, burst, 0xfa17 + round);
            std::rotate(trials.begin(), trials.begin() + 1, trials.end());
            for (auto trial : trials)
                trial(t, round);
        }
    };
    if (validation) {
        for (unsigned n : {193u, 65539u, 262147u})
            for (unsigned holes : {n / 43, n * 2 / 5})
                measure(n, holes, 37);
    } else {
        for (unsigned n : {128u, 4096u, 65536u, 1048576u})
            for (unsigned holes : {0u, n / 128, n / 2, n * 7 / 8})
                measure(n, holes, 1);
    }
}
