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
