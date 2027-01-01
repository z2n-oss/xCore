#include "bench/array.hpp"
#include "bench/layout.hpp"
#include "bench/measure.hpp"
#include "client/console.hpp"
#include <xc/objects.hpp>
#include <xc/thread.hpp>

namespace {
using namespace services;
constexpr u64 limit_ms = 10000;
enum class Pattern { dense, collide, cluster, hot, parallel, isolated, alias, stagger };

struct Run {
    const char *name;
    Pattern pattern;
    u32 workers, rounds, batch{1};

    u32 samples() const { return rounds * workers / batch; }

    bool separate() const { return pattern == Pattern::isolated || pattern == Pattern::alias; }
};

constexpr Run runs[] = {
    {"small", Pattern::dense, 4, 512},       {"dense", Pattern::dense, 192, 8},
    {"collide", Pattern::collide, 192, 8},   {"cluster", Pattern::cluster, 192, 8},
    {"hot", Pattern::hot, 96, 96, 8},        {"parallel", Pattern::parallel, 16, 64},
    {"isolated", Pattern::isolated, 16, 64}, {"alias", Pattern::alias, 16, 64},
    {"stagger", Pattern::stagger, 19, 64}};

struct alignas(64) Progress {
    u64 retries{}, wakes{};
};

struct Team {
    Run run;
    u32 lanes;
    u32 arrived{}, step{};
    u64 elapsed{};
    benchmark::Column<Progress> progress{};
    benchmark::Column<u64> timings{};
    benchmark::Column<u32> words{};

    static constexpr u32 cancelled = 1u << 31;

    bool aborted() const { return __atomic_load_n(&step, __ATOMIC_ACQUIRE) & cancelled; }

    bool fail() {
        for (auto *event : {&arrived, &step}) {
            __atomic_fetch_or(event, cancelled, __ATOMIC_RELEASE);
            wake_word(*event, lanes);
        }
        return false;
    }

    // The parent clocks both boundaries. Do not let early finishers
    // tear down their workers while another lane is still running.
    bool meet(u32 lane, u32 phase) {
        const auto count = phase * (lanes - 1);
        if (lane && __atomic_add_fetch(&arrived, 1, __ATOMIC_ACQ_REL) == count &&
            wake_word(arrived) < 0)
            return fail();
        auto &event = lane ? step : arrived;
        for (;;) {
            const auto seen = __atomic_load_n(&event, __ATOMIC_ACQUIRE);
            if (seen & cancelled)
                return false;
            if (seen >= (lane ? phase : count))
                break;
            auto status = wait_word(event, seen, limit_ms);
            if (status != Status::ok && status != Status::conflict)
                return fail();
        }
        if (lane)
            return true;
        auto now = benchmark::timestamp();
        elapsed = phase == 1 ? now : now - elapsed;
        __atomic_fetch_add(&step, 1, __ATOMIC_RELEASE);
        return wake_word(step, lanes) >= 0 || fail();
    }
};

struct Worker {
    u32 *word{};
    u32 rounds{};
    Thread thread;

    static i32 run(void *argument) {
        auto &self = *static_cast<Worker *>(argument);
        for (unsigned i = 0; i < self.rounds; ++i)
            if (wait_word(*self.word, 0, limit_ms) != Status::ok)
                return 1;
        return 0;
    }
};

// Two deliberate collision sets. Neither hash is a kernel API.
bool select(Pattern pattern, u64 key) {
    if (pattern == Pattern::collide)
        return !(((key ^ environment().pid) * 0x9e3779b97f4a7c15ull) >> 57);
    if (pattern != Pattern::cluster)
        return true;
    key = (key ^ (key >> 30)) * 0xbf58476d1ce4e5b9ull;
    key = (key ^ (key >> 27)) * 0x94d049bb133111ebull;
    return !((key ^ (key >> 31)) & 255);
}

struct Lane {
    Team *team{}, *alias{};
    u32 id{};
    Thread thread;
    u64 child{};

    bool run() {
        auto &t = *team;
        const auto cfg = t.run;
        auto &stats = t.progress[id];
        const bool shared = cfg.pattern == Pattern::alias;
        const bool mixed = cfg.pattern == Pattern::stagger;
        const bool collisions = cfg.pattern == Pattern::collide || cfg.pattern == Pattern::cluster;
        const usize pages = collisions ? 256 : 1;
        auto space = Mapping::allocate(pages);
        benchmark::Array<Worker> workers(cfg.workers);
        benchmark::Array<u32> order(cfg.rounds * cfg.workers);
        if (!space || !workers || !order || pin_cpu(id) != Status::ok)
            return t.fail();
        // Vary the order before starting the clock. Waking in enqueue
        // order would almost always find even colliding keys at the head.
        u32 seed = 0x58434f52u ^ id;
        for (u32 r = 0; r < cfg.rounds; ++r) {
            auto *wave = order.data() + r * cfg.workers;
            for (u32 i = 0; i < cfg.workers; ++i) {
                seed ^= seed << 13;
                seed ^= seed >> 17;
                seed ^= seed << 5;
                const auto dest = seed % (i + 1);
                wave[i] = wave[dest];
                wave[dest] = i;
            }
        }
        ScopeExit release{[&] {
            for (auto &w : workers)
                if (w.thread.id()) {
                    __atomic_store_n(w.word, 1, __ATOMIC_RELEASE);
                    wake_word(*w.word, cfg.workers);
                }
        }};
        auto *local = space->data<u32>();
        usize pos{};
        for (u32 n = 0; n < cfg.workers; ++n) {
            const bool hot = cfg.pattern == Pattern::hot || (mixed && n < 5);
            while (pos < pages * page_size / sizeof(u32) &&
                   !select(cfg.pattern, detail::address(local + pos)))
                ++pos;
            if (pos == pages * page_size / sizeof(u32))
                return t.fail();
            auto &w = workers[n];
            w.word = shared ? &t.words[id * cfg.workers + n] : local + (hot ? 0 : pos);
            w.rounds = cfg.rounds;
            pos += mixed ? 41 : 1;
            if (t.aborted() || w.thread.start_on(Worker::run, &w, id) != Status::ok)
                return t.fail();
        }
        yield();
        if (!t.meet(id, 1))
            return false;
        const auto end = clock_ms() + limit_ms;
        auto *times = &t.timings[id * cfg.samples()];
        for (u32 r = 0; r < cfg.rounds; ++r) {
            if (mixed && r % 5 == id % 5)
                yield();
            for (u32 n = 0; n < cfg.workers; n += cfg.batch) {
                // Each shared lane addresses its neighbor via another mapping.
                const auto i = order[r * cfg.workers + n];
                auto &word = shared ? alias->words[((id + 1) % t.lanes) * cfg.workers + i]
                                    : *workers[i].word;
                const auto start = benchmark::timestamp();
                for (u32 left = cfg.batch; left;) {
                    const auto done = wake_word(word, left);
                    if (done < 0 || u64(done) > left)
                        return t.fail();
                    left -= u32(done);
                    if (left) {
                        ++stats.retries;
                        if (t.aborted() || clock_ms() >= end)
                            return t.fail();
                        yield();
                    }
                }
                *times++ = benchmark::timestamp() - start;
                stats.wakes += cfg.batch;
            }
            yield();
        }
        if (!t.meet(id, 2))
            return false;
        for (auto &w : workers) {
            auto rc = w.thread.join();
            if (!rc || *rc)
                return t.fail();
        }
        release.release();
        return true;
    }

    static i32 start(void *arg) { return static_cast<Lane *>(arg)->run() ? 0 : 1; }
};

bool report(Team &team) {
    const auto run = team.run;
    const auto count = run.samples();
    u64 worst{}, wakes{}, retries{};
    for (u32 id = 0; id < team.lanes; ++id) {
        const auto &lane = team.progress[id];
        if (lane.wakes != u64(run.workers) * run.rounds)
            return false;
        wakes += lane.wakes;
        retries += lane.retries;
        worst = max(worst, benchmark::percentiles(&team.timings[id * count], count).p99);
    }
    const auto total = team.lanes * count;
    const auto times = benchmark::percentiles(team.timings.data(), total);
    Text<448> text;
    text.append("WAITSET PASS cpus=")
        .decimal(cpu_count())
        .append(" lanes=")
        .decimal(team.lanes)
        .append(" samples=")
        .decimal(total)
        .append(" wakes=")
        .decimal(wakes)
        .append(" retries=")
        .decimal(retries)
        .append(" p50=")
        .decimal(times.p50)
        .append(" p95=")
        .decimal(times.p95)
        .append(" p99=")
        .decimal(times.p99)
        .append(" p999=")
        .decimal(team.timings[total - 1 - total / 1000])
        .append(" max_tsc=")
        .decimal(team.timings[total - 1])
        .append(" worst_lane_p99=")
        .decimal(worst)
        .append(" elapsed_tsc=")
        .decimal(team.elapsed)
        .append('\n');
    return !text.truncated() && print(text.c_str()) == Status::ok;
}

bool exercise(Run run) {
    const auto cpus = run.pattern >= Pattern::parallel ? cpu_count() : 1u;
    benchmark::Layout layout{sizeof(Team)};
    const auto progress = layout.reserve<Progress>(cpus);
    const auto times = layout.reserve<u64>(cpus * run.samples());
    const auto words = layout.reserve<u32>(cpus * run.workers);
    auto object = create_memory(layout.pages());
    if (!object)
        return false;
    auto first = Mapping::map(object->get(), true);
    auto second = Mapping::map(object->get(), true);
    benchmark::Array<Lane> lanes(cpus);
    if (!first || !second || !lanes)
        return false;
    object->reset();
    auto &team = *::new (first->data()) Team{run, cpus};
    progress.bind(&team, team.progress);
    times.bind(&team, team.timings);
    words.bind(&team, team.words);
    for (u32 id = 0; id < cpus; ++id) {
        auto &lane = lanes[id];
        lane.team = &team;
        lane.alias = second->data<Team>();
        lane.id = id;
        if (!id)
            continue;
        if (run.separate()) {
            auto child = fork_process();
            if (!child) {
                team.fail();
                break;
            }
            if (!*child)
                return lane.run();
            lane.child = *child;
        } else if (lane.thread.start_on(Lane::start, &lane, id) != Status::ok) {
            team.fail();
            break;
        }
    }
    if (!team.aborted())
        lanes[0].run();
    for (u32 id = 1; id < cpus; ++id) {
        auto &lane = lanes[id];
        if (lane.child) {
            auto result = wait_process(lane.child);
            if (!result || result->vector != -1 || result->code)
                team.fail();
        } else if (lane.thread.id()) {
            auto result = lane.thread.join();
            if (!result || *result)
                team.fail();
        }
    }
    return !team.aborted() && report(team);
}
} // namespace

int app_main(const abi::Startup &startup) {
    for (const auto &run : runs)
        if (equal(startup.args, run.name) && exercise(run))
            return 0;
    line("WAITSET FAIL");
    return 1;
}
