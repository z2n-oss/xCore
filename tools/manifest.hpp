#pragma once
#include <xc/units.hpp>
#include <array>
#include <charconv>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>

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

inline Manifest compile(const std::string &text) {
    Manifest output{};
    auto &count = output.header.count;
    unsigned line = 0;
    auto fail = [&](const std::string &why) {
        throw std::runtime_error("service manifest line " + std::to_string(line) + ": " + why);
    };
    std::array<std::string, capacity> dependencies;
    std::array<unsigned, capacity> declared{};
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
            if (count == capacity)
                fail("too many services");
            const std::string name(trim(row.substr(1, row.size() - 2)));
            if (!identifier(name.c_str()) || output.find(name.c_str()) >= 0 ||
                !copy_string(output.units[count].name, sizeof(Unit::name), name.c_str()))
                fail("invalid or duplicate unit " + name);
            declared[count++] = line;
            keys.clear();
            continue;
        }
        const auto split = row.find('=');
        if (!count || split == View::npos)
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
        auto &unit = output.units[count - 1];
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
            dependencies[count - 1] = value;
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
    for (u32 i = 0; i < count; ++i) {
        line = declared[i];
        auto &unit = output.units[i];
        if (!unit.image[0])
            fail("missing image");
        std::istringstream names(dependencies[i]);
        for (std::string name; names >> name;) {
            const auto index = output.find(name.c_str());
            if (index < 0 || (unit.after & (1u << index)))
                fail("unknown or repeated dependency " + name);
            unit.after |= 1u << index;
        }
    }
    u32 order[capacity]{};
    if (const auto *error = output.validate(order))
        throw std::runtime_error(error);
    return output;
}
} // namespace units_compiler
