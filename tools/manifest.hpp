#pragma once
#include <xc/units.hpp>
#include <algorithm>
#include <charconv>
#include <cstring>
#include <functional>
#include <numeric>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace units_compiler {
using namespace xc;
using namespace xc::units;
using View = std::string_view;

inline View trim(View text) {
    const auto start = text.find_first_not_of(" \t\r");
    if (start == View::npos)
        return {};
    return text.substr(start, text.find_last_not_of(" \t\r") + 1 - start);
}

struct Declaration {
    Unit unit{};
    std::string after;
};

struct Source {
    u32 max_applications{};
    std::vector<Declaration> records;
};

inline Source parse(const std::string &text) {
    Source output;
    unsigned line = 0;
    auto fail = [&](const std::string &why) {
        throw std::runtime_error("service manifest line " + std::to_string(line) + ": " + why);
    };
    std::unordered_set<std::string> keys;
    std::istringstream input(text);
    for (std::string raw; std::getline(input, raw);) {
        ++line;
        const auto row = trim(raw);
        if (row.empty() || row.starts_with('#'))
            continue;
        if (row.find('\0') != View::npos)
            fail("embedded NUL");
        if (row.starts_with('[') && row.ends_with(']')) {
            const std::string name(trim(row.substr(1, row.size() - 2)));
            auto &unit = output.records.emplace_back().unit;
            if (!identifier(name.c_str()) ||
                !copy_string(unit.name, sizeof(Unit::name), name.c_str()))
                fail("invalid unit " + name);
            keys.clear();
            continue;
        }
        const auto split = row.find('=');
        if (split == View::npos)
            fail("expected a section or assignment");
        const std::string key(trim(row.substr(0, split)));
        const std::string value(trim(row.substr(split + 1)));
        if (value.empty() || !keys.insert(key).second)
            fail("empty or duplicate " + key);
        auto number = [&] {
            u32 n{};
            const auto *end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, n);
            if (parsed.ec != std::errc{} || parsed.ptr != end)
                fail("expected milliseconds or count for " + key);
            return n;
        };
        if (output.records.empty()) {
            if (key != "max_applications")
                fail("expected a service section");
            output.max_applications = number();
            continue;
        }
        auto &unit = output.records.back().unit;
        if (key == "image") {
            if (!copy_string(unit.image, sizeof(unit.image), value.c_str()))
                fail("image name too long");
        } else if (key == "args") {
            if (!copy_string(unit.args, sizeof(unit.args), value.c_str()))
                fail("arguments too long");
        } else if (key == "type") {
            if (value == "service")
                unit.type = Type::daemon;
            else if (value == "oneshot")
                unit.type = Type::oneshot;
            else if (value == "periodic")
                unit.type = Type::periodic;
            else
                fail("unknown service type");
        } else if (key == "restart") {
            if (value == "never")
                unit.restart = Restart::never;
            else if (value == "on-failure")
                unit.restart = Restart::failure;
            else if (value == "always")
                unit.restart = Restart::always;
            else
                fail("unknown restart policy");
        } else if (key == "autostart") {
            if (value != "yes" && value != "no")
                fail("expected yes or no");
            unit.autostart = value == "yes";
        } else if (key == "after")
            output.records.back().after = value;
        else if (key == "timeout_ms")
            unit.timeout_ms = number();
        else if (key == "stop_ms")
            unit.stop_ms = number();
        else if (key == "period_ms")
            unit.period_ms = number();
        else if (key == "backoff_ms")
            unit.backoff_ms = number();
        else if (key == "window_ms")
            unit.window_ms = number();
        else if (key == "burst") {
            const auto n = number();
            if (!n || n > max_burst)
                fail("invalid retry burst");
            unit.burst = n;
        } else
            fail("unknown key " + key);
    }
    return output;
}

// Compile the graph once on the host. Resolve names independently of input
// order and preserve the earliest declaration when multiple units are ready.
inline std::vector<u8> compile(const Source &source) {
    const auto &records = source.records;
    if (records.empty() || records.size() > ~u32{})
        throw std::runtime_error("invalid unit count");
    const u32 n = records.size();
    std::unordered_map<View, u32> ids;
    for (u32 i = 0; i < n; ++i)
        if (!ids.emplace(records[i].unit.name, i).second)
            throw std::runtime_error("duplicate service " + std::string(records[i].unit.name));
    std::vector<Unit> units(n);
    std::vector<u32> edges, indegree(n), order, names(n);
    std::vector<std::vector<u32>> followers(n);
    for (u32 i = 0; i < n; ++i) {
        units[i] = records[i].unit;
        std::istringstream input(records[i].after);
        const auto start = edges.size();
        for (std::string name; input >> name;) {
            const auto found = ids.find(name);
            if (found == ids.end())
                throw std::runtime_error("unknown dependency " + name);
            if (edges.size() == ~u32{})
                throw std::runtime_error("too many dependency edges");
            edges.push_back(found->second);
            followers[found->second].push_back(i);
        }
        auto first = edges.begin() + start;
        std::sort(first, edges.end());
        if (std::adjacent_find(first, edges.end()) != edges.end())
            throw std::runtime_error("duplicate dependency of " + std::string(units[i].name));
        units[i].end = edges.size();
        indegree[i] = edges.size() - start;
    }

    std::priority_queue<u32, std::vector<u32>, std::greater<>> ready;
    for (u32 i = 0; i < n; ++i)
        if (!indegree[i])
            ready.push(i);
    while (!ready.empty()) {
        const auto i = ready.top();
        ready.pop();
        units[i].rank = order.size();
        order.push_back(i);
        for (auto next : followers[i])
            if (!--indegree[next])
                ready.push(next);
    }
    if (order.size() != n)
        throw std::runtime_error("dependency cycle");
    std::iota(names.begin(), names.end(), 0u);
    std::sort(names.begin(), names.end(),
              [&](u32 a, u32 b) { return View(units[a].name) < View(units[b].name); });

    Header header{
        .count = n, .edges = u32(edges.size()), .max_applications = source.max_applications};
    std::vector<u8> bytes;
    auto append = [&](const auto *ptr, usize count) {
        if (!count)
            return;
        const auto *start = reinterpret_cast<const u8 *>(ptr);
        bytes.insert(bytes.end(), start, start + count * sizeof(*ptr));
    };
    append(&header, 1);
    append(units.data(), n);
    append(edges.data(), edges.size());
    append(order.data(), n);
    append(names.data(), n);
    Manifest manifest;
    if (!manifest.decode({bytes.data(), bytes.size()}))
        throw std::runtime_error("invalid service records, dependencies or intervals");
    return bytes;
}

inline std::vector<u8> compile(const std::string &text) {
    return compile(parse(text));
}
} // namespace units_compiler
