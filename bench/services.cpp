#include "../tools/manifest.hpp"
#include "../tools/archive.hpp"
#include "supervisor/children.hpp"
#include "supervisor/lifecycle.hpp"
#include <xc/heap.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string_view>
#include <vector>

// Keep allocation and release in the timed operation. This host allocator
// isolates supervision from the guest heap, kernel and scheduler.
void *xc::allocate_bytes(usize bytes, usize alignment) {
    return alignment <= alignof(max_align_t) ? std::malloc(bytes) : nullptr;
}

void xc::free_bytes(void *memory) {
    std::free(memory);
}

namespace {
using namespace supervision;
using Pid = decltype(Child{}.pid);

void require(bool value) {
    if (!value)
        std::abort();
}

template <class Run>
void measure(const char *name, unsigned size, unsigned bits, u32 batch, Run run) {
    using Clock = std::chrono::steady_clock;
    std::array<double, 257> samples{};
    u64 checksum = 0;
    auto sample = [&] {
        const auto begin = Clock::now();
        for (u32 i = 0; i < batch; ++i) {
            asm volatile("" ::: "memory");
            checksum += run();
        }
        asm volatile("" ::: "memory");
        return std::chrono::duration<double, std::nano>(Clock::now() - begin).count() / batch;
    };
    for (unsigned i = 0; i < 8; ++i)
        sample();
    for (auto &value : samples)
        value = sample();
    std::sort(samples.begin(), samples.end());
    auto percentile = [&](unsigned p) { return samples[p * samples.size() / 100]; };
    std::printf("%s,%u,%u,%u,%.3f,%.3f,%.3f,%llu\n", name, size, bits, batch, percentile(50),
                percentile(95), percentile(99), static_cast<unsigned long long>(checksum));
}

void registry(u32 n, unsigned bits, u32 seed) {
    require(n != 0);
    Children children;
    std::vector<Pid> live(n);
    for (u32 i = 0; i < n; ++i) {
        live[i] = i + 1;
        require(children.forked(live[i], i) == Status::ok);
    }

    const Pid stride = Pid{1} << (bits / 2);
    std::mt19937 random(seed);
    std::array<u32, 4096> choices{};
    for (auto &index : choices)
        index = random() % n;
    usize position = 0;
    auto pick = [&] { return choices[position++ % choices.size()]; };

    // Replace after retirement, then overlap two generations at one
    // index. The second trace concentrates births toward lower indices.
    measure("replace", n, bits, 48, [&] {
        const auto index = pick();
        auto &pid = live[index];
        const auto previous = children.remove(pid);
        require(previous.pid == pid && previous.image == index);
        pid += stride;
        require(children.forked(pid, index) == Status::ok);
        return index;
    });
    measure("overlap", n, bits, 48, [&] {
        const u64 sample = pick();
        const auto index = u32(sample * sample / n);
        auto &pid = live[index];
        const auto next = Pid(pid + stride);
        require(children.forked(next, index) == Status::ok);
        const auto previous = children.remove(pid);
        require(previous.pid == pid && previous.image == index);
        pid = next;
        return index;
    });
    measure("query", n, bits, 96, [&] {
        const auto index = pick();
        const auto *found = children.find(live[index]);
        require(found && found->image == index && !children.find(live[index] + stride));
        return found->image;
    });
    measure("list", n, bits, 1, [&] {
        u64 cursor = 0, sum = 0;
        while (const auto *child = children.next(cursor))
            sum += child->image;
        require(sum == u64(n) * (n - 1) / 2);
        return sum;
    });
}

// The same source can include the production headers from either side
// of the XCSU transition. Keep these adapters out of the supervisor.
template <class State>
concept Dynamic = requires(const Catalog &catalog) { State::create(catalog); };

template <class State> State start(const Catalog &catalog) {
    if constexpr (Dynamic<State>) {
        auto state = State::create(catalog);
        require(bool(state));
        return std::move(*state);
    } else
        return State(catalog);
}

template <class Data> Bytes records_view(const Data &data) {
    if constexpr (requires { data.data(); })
        return {data.data(), data.size()};
    else
        return {reinterpret_cast<const u8 *>(&data), data.size()};
}

void service_graph(u32 n) {
    std::string source = "[serial]\nimage=serial\n[shell]\nimage=shell\nafter=serial\n";
    std::string after;
    const auto collect = n - 1;
    for (u32 i = 2; i < collect; ++i) {
        const auto name = "job" + std::to_string(i);
        source += "[" + name + "]\nimage=probe\ntype=oneshot\n";
        after += " " + name;
    }
    source += "[collect]\nimage=probe\ntype=oneshot\nautostart=no\nafter=" + after;
    const auto bytes = units_compiler::compile(source);
    const auto images = packing::encode({{"serial", {}}, {"shell", {}}, {"probe", {}}});
    const auto files = boot::Archive::view({images.data(), images.size()});
    const auto catalog = Catalog::decode(records_view(bytes), files);
    require(bool(catalog));
    auto services = start<Lifecycle>(*catalog);
    u64 now = 0;
    auto execute = [&](u32 i) {
        const auto work = services.next(++now);
        require(work.action == Action::launch && work.index == i);
        services.launched(i, i + 1, now);
        if (i < 2)
            require(services.ready(
                        i, i + 1, now, [](Status rc) { return rc; }, [] { return Status::ok; }) ==
                    Status::ok);
        else
            services.exited(i, i + 1, false, 0, now);
    };
    for (u32 i = 0; i < collect; ++i)
        execute(i);
    auto activate = [&](u32 i) { require(services.command(i, Command::start, now) == Status::ok); };
    auto idle = [&] {
        require(services.next(++now).action == Action::idle && services.delay(now) == forever);
        return services.instance(collect).runs;
    };
    measure("idle", n, 0, 128, idle);
    measure("ready", n, 0, 24, [&] {
        activate(collect);
        execute(collect);
        return idle();
    });
    u32 predecessor = 2;
    measure("recheck", n, 0, 16, [&] {
        activate(predecessor);
        activate(collect);
        execute(predecessor);
        if (++predecessor == collect)
            predecessor = 2;
        execute(collect);
        return idle();
    });
}
} // namespace

int main(int argc, char **argv) {
    u32 seed = 1;
    if (argc > 1) {
        const std::string_view text(argv[1]);
        const auto parsed = std::from_chars(text.begin(), text.end(), seed);
        require(argc == 2 && parsed.ec == std::errc{} && parsed.ptr == text.end());
    }
    std::puts("work,size,pid_bits,batch,p50_ns,p95_ns,p99_ns,checksum");
    for (auto count : {6u, 17u, 47u, 137u, 1021u}) {
        if (count < 64)
            registry(count, 32, seed);
        if constexpr (sizeof(Pid) == sizeof(u64))
            registry(count, 64, seed);
    }
    for (auto count : {5u, 10u, 22u, 73u, 193u, 1021u})
        if (count <= 24 || Dynamic<Lifecycle>)
            service_graph(count);
}
