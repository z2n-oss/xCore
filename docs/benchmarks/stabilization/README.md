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

### Private wait probes

The [probe trial](probes/contend.csv) uses six boots at each CPU count,
with separate [lock reports](probes/locks.csv). The 390 boots compare
the original (`baseline8`) and split (`policy8`) kernels with 16 and 32
cached word checks and forced inlining of the whole claimed word
transaction (`fastword`). Only a private wait with a cached mapping,
a timeout and an empty local ready queue can probe. Each check reads
the word before pausing. No additional translation is cached. The last
comparison and wait registration still use the bucket claim.

| Four vCPUs | Actual wakes out of 1,024 | Private p99 | Private time | [Blocked relay p99](probes/relays.csv) |
| --- | ---: | ---: | ---: | ---: |
| Original, 8 checks | 4 | 916 | 178,198 | 14,284 |
| Split, 8 checks | 16.5 | 3,093 | 262,016 | 13,937 |
| 16 checks | 2 | 727 | 188,015 | 14,996 |
| 32 checks | 2 | 743 | 187,642 | 12,731 |
| Inlined, 8 checks | 13 | 3,032 | 216,697 | 16,522 |

The split kernel with eight checks had one run with 512 actual wakes.
With 16 checks, at most five attempts found a waiting peer. The 32-check
version did little more for private waits. Its eight-CPU relay p99 was
17,014 against 14,084 with 16 checks. On eight CPUs the
[RPC controls](probes/channels.csv) gave 6.60 million ordinary and 3.81
million grant RPCs per billion ticks with 16 checks, against 6.54 and
3.82 million with eight checks. Keep 16 as the smaller effective budget.
The scheduler's separate idle polling loop is unchanged.

A further 144 boots checked two possible regressions. On two CPUs the
six-boot run had shown a lower grant median. The
[twelve-boot repeat](repeat/channels.csv) measured 1,202,184, 1,271,494
and 1,274,122 for the original, split and selected kernels respectively.
The [four-CPU repeat](repeat/contend.csv) found a private p99 of 811,
1,424 and 711. Shared echo batch p99 was 49,202, 45,051 and 46,305.
Keep the 2.8% shared echo difference from the untuned split visible.
The shared echo case has a wider spread between boots. Compare both
contended and independent peers again after the admission change.

## Integrated user and kernel checkpoint

The `kernel16` control is a byte-for-byte copy of the selected K6 capture
(`probe16`). The `stabilized` capture is `7cb7d8b`. Each uses its own kernel,
archive and driver. The native request and grant protocol changed in between.
This comparison measures the whole system. Use the same commands above
with tags `a b`, timing workloads `cross grants fanin_grants contend streams
siblings dispatch` and profiles `grants streams`. Only four-CPU cross and
grants used two more tags (`c d`) to check their wider spread. All 104 KVM
boots passed sample, shutdown and resource validation.

| Eight vCPUs | Metric | K6 | Integrated |
| --- | --- | ---: | ---: |
| [Ordinary cross-CPU pairs](integrated/channels.csv) | RPC rate / batch p99 | 5,604,787 / 30,354 | 6,072,517 / 26,725 |
| [Pairs with a grant](integrated/channels.csv) | RPC rate / batch p99 | 3,862,153 / 46,474 | 3,806,994 / 50,296 |
| [Shared grant receiver](integrated/fanin.csv) | RPC rate / batch p99 | 325,140 / 93,294 | 325,460 / 94,214 |
| [Sibling owners](integrated/handles.csv) | Total time | 2,423,424 | 2,431,706 |
| [Pinned handoffs](integrated/dispatch.csv) | p99 | 1,589 | 1,593 |
| [Shared echo](integrated/contend.csv) | Batch p99 | 84,695 | 90,523 |
| [Echo and tmpfs](integrated/streams.csv) | Total time | 17,475,385 | 18,547,394 |

Four-CPU ordinary throughput fell from 3,341,010 to 2,993,742 and grant
throughput from 1,842,558 to 1,710,341. The corresponding p99 values
moved from 26,889 to 27,632 and 52,848 to 52,747. Both variants visit
several timing modes. Keep the four-CPU test for the next routing study.

The two independent services took 7.0%, 6.7% and 6.1% longer at 2, 4 and
8 CPUs. All six boot pairs agree on the direction. The [profiles](integrated/locks.csv)
show zero failed route claims on eight CPUs in both builds. Timing includes
client calls, metadata lookup, service replies and copies. Check these costs
individually before attributing the difference to scheduling.
