# Scheduling coordination

## Measuring unrelated interference

The `interference` program runs pairs of processes on anonymous channels.
Each client exchanges 512 batches of 16 requests. It checks payloads,
tickets, reply identity and CPU placement. On two CPUs the pair shares
CPU 1. On four CPUs it uses CPUs 2 and 3. Eight CPUs run three pairs
on CPUs 2 through 7. The controller on CPU 0 waits for every client.
In `solo` it does no work during the measurement. In `interference` it
starts and joins a worker repeatedly. The worker runs on CPU 1, or on
CPU 0 for a two-CPU machine. There is no shared endpoint between the
controller and the pairs.

The controller publishes its join count once per retirement. A client
checks it after each batch, outside the timed interval. `min_overlap`
is the smallest number of whole batches bounded by observed retirements
across clients. It excludes the first and last batches observing changes.
The wall interval includes the last join. Interpret it with the slowest
client time and check progress on both sides. A faster controller can
create more interference per batch.

Use the [capture workflow](../stabilization/README.md#comparing-two-builds).
One scan of the baseline used the following commands.

```sh
d=artifacts/benchmarks/concurrency
bash scripts/capture.sh "$d/global"
python3 scripts/compare.py "$d/global" --pin 0 2 4 6 8 10 1 3 \
  --cpus 2 4 8 --tags base --timings solo interference \
  --locks solo interference grants streams retire siblings fanin_grants contend
python3 scripts/summarize.py "$d/global" --export "$d/results"
```

## Global drain at entry

The ordinary kernel's loadable bytes match `7cb7d8b`. The archive adds
the workload. A separate profiling kernel emits [per-CPU drain records](baseline/drain.csv)
with the [lock metrics](baseline/locks.csv). Ticket wait ends at acquisition.
Closure starts then and ends when the coordinator can access the data.
It includes scanning empty rows. A busy closure counted at least one
occupied CPU slot. Each such slot counts once, regardless of the number
of polls. Rejected admission counts attempts, so one operation may
contribute several. Shutdown holds the last ticket while it samples.
Its closure has completed and its hold duration is still open.

| vCPUs | [Solo rate / p99](baseline/solo.csv) | [With churn rate / p99](baseline/interference.csv) | Joins / minimum overlap | Busy closures / total under churn | Closure / hold ticks under churn |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 2 | 2,616,954 / 6,130 | 2,497,127 / 7,440 | 232 / 508 | 2,449 / 4,025 | 4,821,646 / 6,806,454 |
| 4 | 1,068,708 / 17,462 | 1,248,185 / 13,438 | 206 / 508 | 2,243 / 3,163 | 6,561,210 / 9,015,982 |
| 8 | 3,454,473 / 15,926 | 3,073,552 / 20,520 | 182 / 506 | 2,782 / 3,351 | 9,919,080 / 12,880,662 |

Rates are RPCs per billion guest TSC ticks. Timing entries are medians
of nine runs in one boot. p99 refers to the batch time. Profile counts
cover three invocations plus startup and shutdown in a different boot.
This first scan identifies costs worth testing. Cross-CPU pairs have
several timing modes, particularly on four CPUs. It takes a paired
experiment to choose a replacement.

At eight CPUs, the mixed workload recorded 80,466 rejected attempts,
4,218 occupied slots and 131,240 ticks of scheduler ticket wait.
The solo profile observed four occupied slots. In contrast, the mixed
echo and tmpfs service profile saw only two busy closures out of 282.
This motivates separate experiments on service data movement.

## Host models of admission

[Three layouts](../../../bench/admission/model.hpp) use the same
sequentially consistent handshake. Readers publish their set and check
closure. A writer closes each selected gate and drains the corresponding
readers. A reader that discovers a peer must preserve its original
protection while extending it. The global control serializes all writers.
The other models reserve the affected process slots in ascending order
before closure. These models isolate cache traffic. They omit VM work,
posting, timer expiration and message copying.

Build `xmake build admission-bench` and run `xmake test admission-bench/admission`
for forced orderings and concurrent payload checks. For timings, run
`build/release/admission-bench rows delay 8 2 300 32 128 0,2,4,6,8,10,1,3`.
Replace the first two arguments with a layout and pattern from the table.
The numeric arguments are lanes, writers, milliseconds, bounded attempts,
delay in PAUSE instructions and CPU list. Use one writer at two lanes.
The [observations](layouts.csv) use the original Clang release harness
before wiring the checks into the same binary. Orders a and b reverse
layout order. Each lane must finish at least 64 transactions before the
deadline. Sum completed transactions and divide by time through the last
completion. Latencies sample one group of 64 every sixteen groups.

| Eight lanes, million transactions/s in orders a and b | Global, 640 B | CPU mask, 4,608 B | Process rows, 20,480 B |
| --- | ---: | ---: | ---: |
| Separate pairs (`disjoint`) | 28.30 / 30.73 | 242.33 / 220.90 | 415.65 / 411.96 |
| Same pair (`match`) | 22.99 / 33.59 | 46.95 / 28.05 | 18.95 / 22.72 |
| Discover the second slot (`extend`) | 23.46 / 35.41 | 33.77 / 38.96 | 34.05 / 34.89 |
| One shared pair with delayed reader (`delay`) | 0.64 / 0.59 | 247.68 / 268.27 | 339.89 / 337.21 |

Neither scoped layout refused a reader of an unrelated pair. Separate
rows keep unrelated writers from reading an active CPU's cache line.
They also need more space and cost another publication for a pair.
In the delayed case the other lanes dominate total throughput. Inspect
the delayed lane separately. The [checks](../../../bench/admission/check.cpp)
verify progress while one matching participant stays suspended. Try
both representations on the real kernel with process lifetime protected
before changing writer serialization.
