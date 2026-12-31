#pragma once
#include "../kernel/index/ranges.hpp"
#include "../kernel/diag/trace.hpp"
#include <xc/boot/archive.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <stdexcept>
#include <vector>

namespace bench {
using namespace kernel::index;
using kernel::trace::Op;
using kernel::trace::Record;

inline void require(bool condition, const char *why) {
    if (!condition)
        throw std::runtime_error(why);
}

// The reference model runs once, outside the measured loop. Give erases
// the identity of the already located interval, just like a range edit.
struct Step {
    Op op;
    u32 slot;
    u64 a, b, c, d, expected;
};

struct Workload {
    std::string name;
    std::vector<Step> setup, steps;
    u32 peak{}, slots{};
};

class Builder {
    struct Value {
        u64 end;
        u32 slot;
    };

    Workload &work_;
    std::map<u64, Value> values_;
    std::vector<u32> unused_;
    u32 allocated_{};

    auto lower(u64 va) {
        auto iter = values_.upper_bound(va);
        return iter != values_.begin() && prev(iter)->second.end > va ? prev(iter) : iter;
    }

    u64 gap(Fit fit) const {
        auto position = max(fit.minimum, minimum_address);
        auto align = [&](u64 x) {
            return align_up(x + fit.alignment - fit.phase, fit.alignment) - fit.alignment +
                   fit.phase;
        };
        position = align(position);
        for (auto [start, value] : values_) {
            if (position + fit.bytes <= start)
                return position;
            if (position < value.end)
                position = align(value.end);
        }
        return position + fit.bytes <= end_address ? position : 0;
    }

  public:
    explicit Builder(Workload &work) : work_(work) {}

    void add(Op op, u64 a, u64 b = 0, u64 c = 0, u64 d = 0) {
        Step s{op, 0, a, b, c, d, 0};
        auto it = lower(a);
        switch (op) {
        case Op::lookup:
        case Op::lower:
            if (it != values_.end() && (op == Op::lower || it->first <= a))
                s.expected = it->first;
            break;
        case Op::gap:
            s.expected = gap({a, b, c, d});
            break;
        case Op::insert:
            require(a < b && (it == values_.end() || it->first >= b), "overlapping trace");
            if (!work_.steps.empty() && work_.steps.back().op == Op::lower &&
                work_.steps.back().a == a)
                work_.steps.pop_back();
            if (unused_.empty())
                s.slot = allocated_++;
            else {
                s.slot = unused_.back();
                unused_.pop_back();
            }
            values_.emplace_hint(it, a, Value{b, s.slot});
            work_.slots = std::max(work_.slots, allocated_);
            work_.peak = std::max(work_.peak, u32(values_.size()));
            s.expected = 1;
            break;
        case Op::resize:
        case Op::erase:
            require(it != values_.end() && it->first == a, "unknown interval");
            s.slot = it->second.slot;
            if (op == Op::erase) {
                unused_.push_back(s.slot);
                values_.erase(it);
            } else {
                require(a < b && (next(it) == values_.end() || b <= next(it)->first),
                        "resize crosses next mapping");
                it->second.end = b;
            }
            break;
        default:
            throw std::runtime_error("unexpected trace event");
        }
        work_.steps.push_back(s);
    }

    void close() {
        while (!values_.empty())
            add(Op::erase, values_.begin()->first);
    }
};

struct Distribution {
    u64 samples{}, sum{}, peak{}, nonzero{};

    void add(u64 n) {
        ++samples;
        sum += n;
        peak = max(peak, n);
        nonzero += n != 0;
    }

    void print(const char *label) const {
        if (samples)
            std::cerr << label << " n=" << samples << " mean=" << double(sum) / samples
                      << " peak=" << peak << " nonzero=" << nonzero << '\n';
    }
};

inline std::vector<Workload> recorded(const std::string &path, const std::string &archive_path) {
    std::ifstream file(path, std::ios::binary);
    kernel::trace::Header header{};
    file.read(reinterpret_cast<char *>(&header), sizeof(header));
    require(file && std::string_view(header.signature, 7) == "XCTRACE" &&
                header.size == sizeof(Record) && header.count <= 65536,
            "trace header");
    // Existing traces retain the XCAR directory order of their own
    // images. Both formats begin with the same eight-byte count header.
    xc::boot::Archive::Header archive{};
    std::ifstream boot(archive_path, std::ios::binary | std::ios::ate);
    const auto bytes = boot.tellg();
    boot.seekg(0);
    boot.read(reinterpret_cast<char *>(&archive), sizeof(archive));
    constexpr u32 legacy = 0x52414358;
    require(boot && (archive.magic == archive.signature || archive.magic == legacy) &&
                bytes >= std::streamoff(xc::boot::Archive::payload_start(archive.count)),
            "archive header");
    std::vector<xc::boot::Entry> entries(archive.count);
    boot.read(reinterpret_cast<char *>(entries.data()), entries.size() * sizeof(entries[0]));
    require(bool(boot), "archive directory");

    struct Space {
        std::string group;
        std::vector<Record> records;
    };

    std::vector<Space> spaces;
    std::map<u64, usize> active;
    Distribution runnable, eligible, handles, offsets;
    for (u32 i = 0; i < header.count; ++i) {
        Record r{};
        file.read(reinterpret_cast<char *>(&r), sizeof(r));
        require(bool(file), "trace truncated");
        const auto source = r.source;
        switch (r.op) {
        case Op::open: {
            require(!active.contains(source) && r.a < archive.count, "address space id");
            const auto &name = entries[r.a].name;
            require(name[0] && !name[sizeof(name) - 1], "archive name");
            const std::string image(name);
            auto group = image == "smp" || image == "dynamic" || image == "forktest"    ? image
                         : image == "vmtest" || image == "selftest" || image == "hello" ? "apps"
                                                                                        : "boot";
            active.emplace(source, spaces.size());
            spaces.push_back({std::move(group), {}});
            break;
        }
        case Op::close:
            active.erase(source);
            break;
        case Op::schedule:
            runnable.add(r.b);
            eligible.add(r.c);
            break;
        case Op::handle:
            handles.add(r.a);
            break;
        case Op::page:
            offsets.add(r.a);
            break;
        default:
            require(active.contains(source), "unregistered address space");
            spaces.at(active.at(source)).records.push_back(r);
        }
    }
    runnable.print("runnable");
    eligible.print("eligible");
    handles.print("handle index");
    offsets.print("shared page index");
    std::map<std::string, Workload> sets;
    for (const auto &space : spaces) {
        for (const auto &key : {space.group, std::string("combined")}) {
            auto &work = sets[key];
            work.name = key;
            Builder builder(work);
            for (const auto &r : space.records)
                builder.add(r.op, r.a, r.b, r.c, r.d);
            builder.close();
        }
    }
    std::vector<Workload> result;
    for (auto &[key, work] : sets) {
        std::array<unsigned, 11> counts{};
        for (const auto &s : work.steps)
            ++counts[u32(s.op)];
        std::cerr << key << " peak=" << work.peak << " operations=" << work.steps.size()
                  << " lookup=" << counts[u32(Op::lookup)] << " lower=" << counts[u32(Op::lower)]
                  << " find=" << counts[u32(Op::gap)] << " insert=" << counts[u32(Op::insert)]
                  << " erase=" << counts[u32(Op::erase)] << " resize=" << counts[u32(Op::resize)]
                  << '\n';
        result.push_back(std::move(work));
    }
    return result;
}

// Spread intervals across a sparse address space. Randomize insertion order
// independently of the position of the backing object in its slab.
inline Workload synthetic(std::string name, u32 n, u32 seed) {
    Workload work{name + "-" + std::to_string(n), {}, {}, 0, 0};
    Builder builder(work);
    std::mt19937 random(seed + n);
    std::vector<u32> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::shuffle(order.begin(), order.end(), random);
    auto address = [](u32 i) { return minimum_address + u64(i) * 8 * page_size; };
    for (auto i : order)
        builder.add(Op::insert, address(i), address(i) + page_size * (1 + i % 6));
    if (name != "build") {
        work.setup.swap(work.steps);
        for (unsigned j = 0; j < 4096; ++j) {
            const auto i = u32(random() % n);
            const auto a = address(i);
            if (name == "lookup")
                builder.add(Op::lookup, a + random() % (8 * page_size));
            else if (name == "edit") {
                builder.add(Op::lower, a);
                builder.add(Op::erase, a);
                builder.add(Op::insert, a, a + page_size * (1 + i % 6));
            } else {
                const auto alignment = page_size << (random() % 5);
                const auto phase = (random() % (alignment / page_size)) * page_size;
                builder.add(Op::gap, page_size * (1 + random() % 10), alignment, phase, a);
            }
        }
    } else
        builder.close();
    return work;
}

inline Workload churn(unsigned seed) {
    Workload work{"check", {}, {}, 0, 0};
    Builder builder(work);
    std::mt19937 random(seed);
    std::array<bool, 768> live{};
    for (unsigned j = 0; j < 24000; ++j) {
        auto i = random() % live.size();
        const auto a = (8 * i + 1) * page_size;
        if (!live[i]) {
            live[i] = true;
            builder.add(Op::insert, a, a + page_size);
        } else if (random() % 3) {
            live[i] = false;
            builder.add(Op::erase, a);
        } else
            builder.add(Op::resize, a, a + page_size * (1 + random() % 8));
        builder.add(Op::lookup, a + random() % (8 * page_size));
        builder.add(Op::lower, a + random() % (8 * page_size));
        builder.add(Op::gap, page_size * (1 + random() % 9), page_size * 8,
                    page_size * (random() % 8), a);
    }
    builder.close();
    return work;
}
} // namespace bench
