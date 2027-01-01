#include "bench/affinity.hpp"
#include "client/console.hpp"
#include <xc/ownership.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;
using abi::Call;
constexpr u32 rounds = 4;
constexpr u32 migrations = 8;
constexpr u32 waits_per_cpu = 32;
constinit thread_local volatile u64 marker = 0;

// The architected FXSAVE64 offsets. Ignore reserved bytes, the instruction
// pointers and the hardware-specific MXCSR mask during comparisons.
struct alignas(16) Image {
    u16 control;
    u8 prefix[22];
    u32 mxcsr;
    u8 rest[132];
    u64 xmm[32];
    u8 tail[96];
};

static_assert(sizeof(Image) == 512 && offsetof(Image, mxcsr) == 24 && offsetof(Image, xmm) == 160);

struct Observation {
    i64 result;
    u64 second;
    bool intact;

    bool matches(i64 expected) const { return intact && result == expected; }

    bool matches(i64 expected, u64 value) const { return matches(expected) && second == value; }
};

class Pattern {
    Image image_{};
    u64 integer_;
    u64 tp_;
    const bool direct_{environment().fsgsbase};

  public:
    explicit Pattern(u32 tag) : integer_(0x11223344550000ull + tag), tp_(thread_pointer()) {
        const auto rounding = (tag % 3) + 1;
        image_.control = 0x37f | (rounding << 10);
        image_.mxcsr = 0x1f80 | (rounding << 13);
        for (usize i = 0; i < 32; ++i)
            image_.xmm[i] = integer_ ^ ((i + 1) * 0x9e3779b97f4a7c15ull);
        marker = integer_;
        if (direct_)
            asm volatile("wrgsbase %0" ::"r"(detail::address(&tp_)) : "memory");
    }

    u64 alternate() const { return direct_ ? detail::address(&tp_) : tp_; }

    bool current() const { return tp_ && tp_ == thread_pointer() && marker == integer_; }

    // One block saves the C++ caller's floating-point environment, installs a
    // pattern, crosses the selected boundary, captures the live registers and
    // restores the caller's state. No C++ call may touch the sentinels.
    template <bool Handoff = false>
    [[gnu::noinline]] Observation observe(Call call, u64 a = 0, u64 b = 0, u64 c = 0) const {
        Image saved{}, actual{};
        u64 integer, fs, live{}, gs{};
        i64 result = i64(call);
        asm volatile("fxsave64 %[saved]\n"
                     "fxrstor64 %[pattern]\n"
                     "fildq %[input]\n"
                     "cmpb $0, %[direct]\n"
                     "je 3f\n"
                     "wrfsbase %[probe]\n"
                     "3:\n"
                     ".if %c[handoff]\n"
                     // Peers pinned to the same CPU can only make progress here if
                     // the kernel preempts them. Each owns one aligned progress word.
                     "xorl %%ecx, %%ecx\n"
                     "1: incl %%ecx\n"
                     "movl %%ecx, (%%rdi)\n"
                     "2: pause\n"
                     "cmpl %%ecx, (%%rsi)\n"
                     "jb 2b\n"
                     "cmpl %[count], %%ecx\n"
                     "jb 1b\n"
                     "movl %%ecx, %%eax\n"
                     ".else\n"
                     "syscall\n"
                     ".endif\n"
                     "cmpb $0, %[direct]\n"
                     "je 4f\n"
                     "rdfsbase %%r11\n"
                     "movq %%r11, %[live]\n"
                     "wrfsbase %[home]\n"
                     "rdgsbase %%r11\n"
                     "movq %%r11, %[gs]\n"
                     "4:\n"
                     "fxsave64 %[actual]\n"
                     "fistpq %[output]\n"
                     "movq %%fs:0, %%r11\n"
                     "movq %%r11, %[fs]\n"
                     "fxrstor64 %[saved]"
                     : "+&a"(result), "+&S"(b),
                       "+&d"(c), [saved] "+m"(saved), [actual] "+m"(actual), [output] "=m"(integer),
                       [fs] "=m"(fs), [live] "+m"(live), [gs] "+m"(gs)
                     : [direct] "m"(direct_), [probe] "r"(alternate()), [home] "r"(tp_),
                       [pattern] "m"(image_), [input] "m"(integer_), [handoff] "i"(Handoff),
                       [count] "i"(rounds), "D"(a)
                     : "rcx", "r11", "cc", "memory");
        const bool ok = (!direct_ || (live == alternate() && gs == alternate())) && fs == tp_ &&
                        integer == integer_ && marker == integer_ &&
                        actual.control == image_.control && actual.mxcsr == image_.mxcsr &&
                        !memcmp(actual.xmm, image_.xmm, sizeof(actual.xmm));
        return {result, b, ok};
    }
};

struct Lane {
    u32 index;
    u32 (&progress)[2];
    u64 tp{};
};

i32 worker(void *argument) {
    auto &mine = *static_cast<Lane *>(argument);
    mine.tp = thread_pointer();
    u64 initial{};
    if (environment().fsgsbase)
        asm volatile("rdgsbase %0" : "=r"(initial));
    if (initial)
        __builtin_trap();
    Pattern state(mine.index);
    const auto held = state.observe<true>(Call::yield, detail::address(&mine.progress[mine.index]),
                                          detail::address(&mine.progress[1 - mine.index]));
    if (!held.matches(rounds) || cpu() != 0)
        return 1;

    const auto tid = thread_id();
    for (unsigned i = 0; i < migrations; ++i) {
        const auto target = (i + 1) % 2;
        const auto mask = 1ull << target;
        const auto before = clock_ms();
        if (!state.observe(Call::affinity, 0, mask).matches(0) ||
            !state.observe(Call::core).matches(target) || cpu() != target || affinity() != mask ||
            !state.observe(Call::affinity).matches(0, mask))
            return 2;
        if (!state.observe(Call::self).matches(tid) ||
            !state.observe(Call::get_thread_pointer).matches(i64(state.alternate())))
            return 3;
        const auto now = state.observe(Call::clock);
        if (!now.intact || now.result < i64(before) || i64(clock_ms()) < now.result ||
            !state.observe(Call::yield).matches(0) || !state.current())
            return 4;
    }
    return 0;
}

bool peers() {
    u32 progress[2]{};
    Lane lanes[2]{{0, progress}, {1, progress}};
    Thread threads[2];
    const auto before = statistics();
    const auto first = cpu_statistics(0);
    if (threads[0].start(worker, &lanes[0], 1) != Status::ok)
        return false;
    if (threads[1].start(worker, &lanes[1], 1) != Status::ok) {
        // Release the first peer before its automatic join.
        __atomic_store_n(&progress[1], rounds, __ATOMIC_RELEASE);
        return false;
    }
    for (auto &thread : threads) {
        auto status = thread.join();
        if (!status || *status) {
            Text<80> diagnostic;
            line(diagnostic.append("cpustate worker code=")
                     .decimal(status ? u32(*status) : u32(-i32(status.error())))
                     .c_str());
            return false;
        }
    }
    const auto last = cpu_statistics(0);
    const auto after = statistics();
    return lanes[0].tp && lanes[1].tp && lanes[0].tp != lanes[1].tp && progress[0] == rounds &&
           progress[1] == rounds && after.preemptions > before.preemptions && first && last &&
           last->timer_irqs > first->timer_irqs;
}

// Each normal wait has to block. A changed word means a peer failed.
// Exchange CPU assignments between bursts while keeping different live
// TLS, x87 and SSE patterns in the two threads.
struct Exchange {
    u32 words[2]{};

    void cancel() {
        for (auto &word : words) {
            __atomic_store_n(&word, 1, __ATOMIC_RELEASE);
            wake_word(word);
        }
    }

    bool run(unsigned id) {
        Pattern state(4 + id);
        auto &word = words[id];
        const auto send = [&] {
            const auto start = clock_ms();
            for (unsigned i = 0; !__atomic_load_n(&word, __ATOMIC_ACQUIRE); ++i) {
                const auto woke = wake_word(words[1 - id]);
                if (woke == 1)
                    return true;
                if (woke < 0 || clock_ms() - start > 2000)
                    return false;
                if (!(i % 32))
                    yield();
                else
                    asm volatile("pause");
            }
            return false;
        };
        for (unsigned epoch = 0; epoch < migrations; ++epoch) {
            const auto target = id ^ (epoch % 2);
            if (!state.observe(Call::affinity, 0, 1u << target).matches(0))
                return false;
            for (unsigned i = 0; i < waits_per_cpu; ++i) {
                if ((!id && !send()) ||
                    !state
                         .observe(Call::wait_word, detail::address(&word), 0,
                                  Deadline::after(2000).absolute_ns())
                         .matches(0) ||
                    cpu() != target || !state.current() || (id && !send()))
                    return false;
            }
        }
        return true;
    }
};

bool blocked_peers() {
    Exchange exchange;
    Thread peer;
    if (peer.start(
            [](void *argument) -> i32 {
                auto &pair = *static_cast<Exchange *>(argument);
                if (pair.run(0))
                    return 0;
                pair.cancel();
                return 1;
            },
            &exchange, 1) != Status::ok)
        return false;
    const bool ok = exchange.run(1);
    if (!ok)
        exchange.cancel();
    auto status = peer.join();
    return ok && status && !*status;
}

bool fork_state() {
    const auto pid = environment().pid;
    const auto before = clock_ms();
    const auto tid = thread_id();
    Pattern state(2);
    const auto forked = state.observe(Call::fork_process);
    if (forked.result < 0)
        return false;
    if (!forked.result) {
        if (!forked.intact || !state.current() || environment().pid == pid || thread_id() == tid ||
            !state.observe(Call::self).matches(thread_id()) || clock_ms() < before)
            exit_process(1);
        Pattern child(3);
        exit_process(child.observe(Call::yield).matches(0) && child.current() ? 0 : 2);
    }
    auto status = wait_process(forked.result);
    return status && status->vector == -1 && status->code == 0 && forked.intact &&
           state.current() && state.observe(Call::self).matches(tid);
}

bool exercise(const benchmark::Affinity &mask) {
    if (cpu_count() < 2 || !mask || set_affinity(2) != Status::ok)
        return false;
    ScopeExit restore{[&] { (void)mask.apply(); }};
    if (!peers() || marker) {
        line("FAIL cpustate peers");
        return false;
    }
    if (!blocked_peers()) {
        line("FAIL cpustate blocked peers");
        return false;
    }
    if (!fork_state()) {
        line("FAIL cpustate fork");
        return false;
    }
    return true;
}
} // namespace

int app_main(const abi::Startup &) {
    const benchmark::Affinity original;
    if (!exercise(original) || !original.current()) {
        line("CPUSTATE FAIL");
        return 1;
    }
    Text<100> report;
    line(report.append("CPUSTATE PASS peers=2 rounds=")
             .decimal(rounds)
             .append(" migrations=")
             .decimal(2 * migrations)
             .append(" fork=1 blocked=")
             .decimal(2 * migrations * waits_per_cpu)
             .append(environment().fsgsbase ? " user_bases=1" : " user_bases=0")
             .c_str());
    return 0;
}
