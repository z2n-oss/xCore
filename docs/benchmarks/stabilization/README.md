# Kernel split and recovery console checkpoints

## Comparing two builds

The host utilities use Bash and Python 3 with the standard library. xmake
still selects the toolchain and builds all binaries. For each source state
run `bash scripts/capture.sh artifacts/benchmarks/NAME` from the repository
root. Choose an unused directory. Capture selects release mode, saves the
revision and outstanding source patch, builds the drivers, and records the
production and instrumented volumes with SHA-256 digests.

Run only trusted local captures. The comparison executes the host drivers
from each directory. For example, after capturing `before` and `after` on a
machine with six physical cores and two hardware threads per core, run

```sh
d=artifacts/benchmarks
python3 scripts/compare.py "$d/before" "$d/after" \
  --pin 0 2 4 6 8 10 1 3 --cpus 2 4 8 --tags a b c d \
  --timings grants cross fanin_grants contend relays streams dispatch handles siblings \
  --locks grants cross fanin_grants contend relays streams dispatch handles siblings retire
python3 scripts/summarize.py "$d/before" "$d/after" --export "$d/results"
```

Choose host CPU IDs from `lscpu -e`. Each guest gets a prefix of the pin
list. The first six vCPUs on this host run on different physical cores.
The last two share the cores of the first two. The order of variants
reverses between series at each CPU count. The script runs one QEMU at a
time. Each timed boot warms up once and measures nine runs. The drivers
verify results, check six resource counts against the warmed guest and
shut down cleanly. The separate lock kernel runs three times per boot and
includes startup and shutdown in its counters. A new comparison uses new
directories or fresh tags. Keep incomplete trials for diagnosis.

The summary checks the manifests and matching sets of boots. It compares
each timing field with the serial transcript and each lock count with
the binary report. Export keeps all observations. Use the median of the
individual run percentiles to describe a typical run. This statistic
cannot estimate the p99 of all individual requests across runs. Rates
are RPCs per billion guest TSC ticks. Other timings here are guest TSC
ticks. See the [workload descriptions](../README.md).

## Kernel checkpoint

The `control` volume is the selected [transfer build](../README.md#grant-transfer)
from the source state recorded in `445d719`. Its original capture is
`4159a41` plus the recorded classification patch. The `split` kernel
is `df601c2`. Both used identical host drivers and byte-identical guest
archives. Production text decreased from 104,022 to 102,982 bytes. Data
and BSS sizes stayed constant. The trap entry symbol shrank from 8,471
to 1,442 bytes. Scheduling, IPC and word operations now have explicit
direct calls.

This matrix contains 390 KVM boots. Tags `a` and `b` include all timing
cases. Tags `c` through `f` repeat everything except handle churn. The
two-CPU cross and four-CPU contention cases received twelve additional
boots per kernel. The [lock reports](locks.csv) include two retire boots
per configuration. Each retire invocation checks 12 joins, 12 stops and
144 replies. These runs include deliberate delays, so only lock counts
are compared. The eight-CPU split kernel recorded a median 1,327.5
scheduler acquisitions and 27.5 queued turns during retirement. Total
hold time includes the cost of closing admission. The counters cannot
yet isolate that portion.

| Eight vCPUs | Metric | Control | Split |
| --- | --- | ---: | ---: |
| [Ordinary cross-CPU pairs](channels.csv) | RPC rate / batch p99 | 6,217,810 / 26,153 | 6,285,144 / 26,200 |
| [Pairs with a grant](channels.csv) | RPC rate / batch p99 | 3,722,858 / 56,585 | 3,814,436 / 52,960 |
| [Shared grant receiver](fanin.csv) | RPC rate / batch p99 | 322,466 / 93,931 | 324,538 / 93,231 |
| [Independent handle owners](handles.csv) | Total time | 1,990,513 | 1,918,481 |
| [Sibling handle owners](handles.csv) | Total time | 2,512,388 | 2,451,233 |
| [Pinned handoffs](dispatch.csv) | p99 | 1,604 | 1,594 |
| [Blocked relays](relays.csv) | p99 | 14,845 | 13,026 |
| [Concurrent echo and tmpfs](streams.csv) | Total time | 17,273,030 | 17,305,738 |
| [Shared echo](contend.csv) | Batch p99 | 87,084 | 90,041 |

### Sensitivity to placement and code generation

The two-CPU ordinary cross workload has two distinct modes. Splitting at
1.8 million RPCs per billion ticks gives low and high medians of 1.48
and 2.19 million for the control, 1.46 and 2.15 million for the split.
The share in the fast group changed from 89/162 to 60/162. This moved
the overall median from 2.13 to 1.47 million. Both the frequency of each
mode and the performance within it matter. An initial loss at eight CPUs
did not recur over six series.

The four-CPU private handoff p99 in `contend` rose from 822 to 1,544.
A [second experiment](inlining/contend.csv) compared fresh copies of the
two kernels (`baseword`, `plainword`) with forced inlining of the word
operation (`forceword`) and a whole-kernel ThinLTO build (`thin`). The
168 boots include [RPC controls](inlining/channels.csv) and
[lock profiles](inlining/locks.csv). Four-CPU private p99 was 856,
1,685, 1,123 and 1,065 respectively. The compiler had already inlined
the operation on the claimed path. Forcing it further changed the
ordered path and layout. ThinLTO increased production text to 120,254
bytes. Neither change showed a reliable advantage across the controls.
Keep the normal compilation policy and inspect actual blocking counts.
