#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace {
bool builtins() {
    using Uint = unsigned __int128;
    constexpr Uint dividend = (Uint(1) << 127) + 101;
    constexpr Uint divisor = (Uint(1) << 68) + 17;
    constexpr __int128 negative = -(__int128(1) << 121) - 45;
    constexpr __int128 positive = (__int128(1) << 66) - 1;
    volatile Uint x = dividend, y = divisor;
    volatile __int128 a = negative, b = positive;
    return x / y == dividend / divisor && x % y == dividend % divisor &&
           a / b == negative / positive && a % b == negative % positive;
}

bool ceiling() {
    float (*volatile up)(float) = ::ceilf;
    return up(INFINITY) == INFINITY && up(-INFINITY) == -INFINITY && std::isnan(up(NAN)) &&
           std::bit_cast<uint32_t>(up(-0.0f)) == 0x80000000u &&
           std::bit_cast<uint32_t>(up(0.0f)) == 0 &&
           std::bit_cast<uint32_t>(up(-0x1p-149f)) == 0x80000000u && up(0x1p-149f) == 1.0f &&
           up(12.5f) == 13.0f && up(-12.5f) == -12.0f && up(8388607.5f) == 8388608.0f &&
           up(8388609.0f) == 8388609.0f;
}
} // namespace

int main() {
    if (!builtins() || !ceiling())
        return 7;
    std::vector<int> values{4, 1, 3, 2, 5};
    std::ranges::sort(values);
    auto odd = values | std::views::filter([](int n) { return n % 2; });
    std::map<int, std::string> names;
    std::unordered_map<std::string, int> lookup;
    for (int n : odd) {
        auto &name = names[n];
        name.append(64, char('a' + n));
        lookup.emplace(name, n);
    }
    if (names.size() != 3 || lookup.at(std::string(64, 'd')) != 3)
        return 1;
    auto copy = std::make_shared<std::string>(names.at(1));
    if (copy->size() != 64 || copy->substr(0, 2) != "bb")
        return 2;
    try {
        (void)values.at(5);
        return 3;
    } catch (const std::out_of_range &) {
    }
    errno = 0;
    auto error = std::make_error_code(std::errc::invalid_argument);
    if (error.value() != EINVAL || error.message().empty() || errno)
        return 4;
    auto formatted = std::format("{:#06x} {:.4}", values.back(), *copy);
    if (formatted != "0x0005 bbbb")
        return 5;
    std::array<char, 5> buffer{};
    auto [end, size] = std::format_to_n(buffer.begin(), 4, "{}", formatted);
    if (size != 11 || end != buffer.begin() + 4 || std::string_view(buffer.data()) != "0x00")
        return 6;
    std::string decimal = std::format("{:.2f}", 3.125);
    double parsed{};
    auto [ptr, ec] = std::from_chars(decimal.data(), decimal.data() + decimal.size(), parsed);
    if (decimal != "3.12" || ptr != decimal.data() + decimal.size() || ec != std::errc{} ||
        parsed != 3.12)
        return 8;
    size_t consumed{};
    if (std::stoi("123x", &consumed) != 123 || consumed != 3 || std::to_string(-42) != "-42" ||
        std::stof("0.5") != 0.5f || std::stod("12e3") != 12000 ||
        std::stold("0x1.0000000000000002p0") != 0x1.0000000000000002p0L)
        return 9;
    try {
        (void)std::stod("1e5000");
        return 10;
    } catch (const std::out_of_range &) {
    }
    if (std::stod(std::to_string(0.25)) != 0.25 || std::stold(std::to_string(1.25L)) != 1.25L)
        return 11;
    return 59;
}
