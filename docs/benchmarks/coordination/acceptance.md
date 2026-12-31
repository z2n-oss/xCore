# IPC acceptance under variable load

Use [the baseline policy](../baselines.md#independent-validation-and-deletion).
The three traces below were frozen before the [reply design](simplification.md#encoding-reply-scope)
was selected. They now serve as regression tests. A revision informed
by these measurements needs a different independent check.

## Inputs

Run the [native client](../../../user/bench/ipc/holdout.cpp) as
`holdout a`, `holdout b` or `holdout c`. Each lane has a client and a
private listener. All clients can also use the same public listener on
CPU 0. Each complete group of 16 submissions exercises every width
from 1 through 16 once, with a different starting position across lanes.
The [trace](../../../user/bench/ipc/holdout_trace.hpp) defines CPU
placement, offered work and destination for each request. Each client
checks exactly one result per slot, including message and ticket identity.
Only explicit busy completions can be retried.

| Trace | Traffic | Timing rows |
| --- | --- | --- |
| A | Occasional shared batches among mostly private exchanges | [Private handoffs](holdout/holdout_a.csv) |
| B | Different shares per client, mixed destinations in a single submission | [Interleaved destinations](holdout/holdout_b.csv) |
| C | Repeated fan-in bursts with more runnable work than CPUs | [Bursts](holdout/holdout_c.csv) |

The controller measures from release to completion on the same CPU.
Keep setup, warmup, sorting and teardown outside the interval. Rates
are completed requests per billion guest TSC ticks. The percentiles
describe entire batches. A [lane](holdout/holdout_lanes.csv) reports
how much work it finished before observing the first completion of
another lane or its own. The minimum such fraction in parts per million
is `early_ppm`. The ratio of slowest to fastest lane rate in the same
units is `fairness_ppm`. The two measure different aspects of progress.
All lanes must finish. A Python [decoder](../../../scripts/holdout.py)
reconstructs placements and work counts independently and checks each
serial record against the timing and resource snapshots.

## First acceptance study

Use QEMU 11.2.0, q35, KVM, host CPU, 256 MiB and the prefix of
`0 2 4 6 8 10 1 3` for 3, 5 and 7 vCPUs. The host has six physical
cores with adjacent even and odd siblings. The seventh vCPU shares a
core with CPU 0. The firmware is `/usr/share/edk2/x64/OVMF.4m.fd`
with SHA-256 `8985ccc0468b62b941acc9162a9088f28b9d5679fffb6c4f31e828d6442b0476`.
The frozen design has SHA-256
`74d08738760974af0ccbb8561ca086bb2f9db7f63d57dad409a89cbd88f9c682`.

| Capture | Kernel |
| --- | --- |
| basehold | Preceding scoped implementation with destination hints |
| holdchosen | Frozen keyloop candidate |
| globalhold | Earlier global writer, matching legacy lock decoder |
| callhold | Caller-only admission with the same copy implementation |
| foldhold | Inline the single remaining port lookup helper in keyloop |

All archives and release drivers within the study match byte for byte.
Overlay the guest and driver changes on each kernel. Use the existing
[comparison procedure](../stabilization/README.md#comparing-two-builds)
with these arguments for fresh captures in table order.

```sh
python3 scripts/compare.py "$@" --pin 0 2 4 6 8 10 1 3 --cpus 3 5 7 \
  --tags a b c d --timings holdout_a holdout_b holdout_c \
  --locks holdout_a holdout_b holdout_c
python3 scripts/summarize.py "$@" --export "$output"
```

Each of 180 release boots has one warmup and nine measurements.
[Lock records](holdout/locks.csv) and [drains](holdout/drain.csv)
come from 45 separate instrumented boots, three invocations each.
[Handoff counts](holdout/handoff.csv) are deltas over the nine measured
invocations. [Paired medians](holdout/holdout_pairs.csv) retain the
direction for every boot pair and the pooled median. Each metric has
its own best control.

The first attempt at a lock profile compared free pages before the
first program launch with the end of the third run. It failed with
52,084 and 52,083 free pages on the preceding build. Preserve that
failure in the local `hold-cold` archive. Sample after the first
launch and after the third for all profiles. This matches the timing
driver's warmed resource check. The three completed timing boots had
identical images, inputs and drivers and were reused. All 225 boots
passed the warmed checks. The complete capture manifest has SHA-256
`bd1ee4906d76ee5d86f4b7f46de9039a1dd77aa6a6fd11fdd1b7e7896af1fffe`.

## Decision

Reopen the candidate. Against basehold the rate rose 3.5%, 9.4%
and 13.7% for A and 19.0%, 4.0% and 3.2% for C. B rose 17.1% at
three CPUs, then fell 6.1% and 7.4% at five and seven CPUs. Batch
p99 grew 6.1% and 8.0% there. Minimum early progress declined in all
four pairs on both larger configurations. At three CPUs C lost 3.6%
in rate balance in all four pairs despite faster overall completion.
At seven CPUs C's slowest lane p99 was 12.4% worse than the global
control. Its early progress fell from roughly 10% to 5%.

The B profiles at five and seven CPUs show writer acquisitions rising
from 3,102 to 3,839 and from 5,106 to 6,057. Failed endpoint claims
fell from 4,866 to 2,881 and from 4,405 to 2,956. A smaller number
of failed claims can reflect earlier fallback. Separate the retry
policy from the ownership model before accepting either. Compare the
old retry bounds, waiting for an actual writer release, avoiding a
known ineligible attempt and admitting all peers of a mixed prefix.
Keep the same delivery loop and resource checks across those designs.

## Why the mixed prefix queued

[168 further boots](reopen/holdout_b.csv) use two orders and separate
profiles of B and C. All seven builds run the original guest. Compare
each mechanism against `mixedstart`, the frozen candidate. The
preceding kernel is `mixedprev`. A reporting guard for an empty
population was added to the test after the freeze. It changes the
guest ELF by 16 text bytes and runs after the last timed sample.
Keep the original bytes for every comparison in this series.

| Implementation | Change | B rate in millions at 3 / 5 / 7 CPUs | B writer tickets at 5 / 7 CPUs |
| --- | --- | --- | --- |
| mixedprev | Preceding scoped writer | 1.89 / 1.81 / 1.73 | 3,120 / 5,122 |
| mixedstart | Admission with one bound | 2.11 / 1.70 / 1.65 | 4,119 / 5,972 |
| widephase | Restore separate refusal and conflict limits | 2.10 / 1.82 / 1.64 | 3,144 / 5,093 |
| oneturn | On initial refusal, observe the current writer release once | 1.85 / 1.73 / 1.79 | 3,238 / 5,152 |
| skiptry | Go straight to the writer for a known ineligible prefix | 2.13 / 1.74 / 1.76 | 4,206 / 6,062 |
| claimmix | Claim each involved endpoint once and use common per-entry delivery | 2.24 / 2.38 / 1.95 | 2,370 / 2,895 |
| mixturn | Add the release wait to claimmix | 2.25 / 2.03 / 1.91 | 1,896 / 2,477 |

The separate refusal limit restored earlier ticket counts but left
the seven-CPU loss. A writer also excludes unrelated clients of its
peers while it discovers and commits a mixed batch. Allowing
per-endpoint delivery removed much of this serialization. At seven
CPUs B's [queued tickets](reopen/locks.csv) fell from 4,507 to
1,620 and total ticket wait fell from 31.8 to 12.1 million ticks.
The [batch p99](reopen/holdout_b.csv) fell from 53,932 to 47,092.
Endpoint claim conflicts rose from 2,263 to 69,780 and minimum early
progress remained below mixedprev. At five CPUs C's p99 grew by 19%
against mixedprev when waiting for the writer was added to claimmix.
Do not add the extra wait. Inspect the repeated work within admission.

The group trial holds a bounded array of scoped claims. Resolve and
protect peers before publishing anything. The ordinary per-entry loop
applies both to a fully claimed set and to a writer. Mixed attachments
still require the ordered handle transaction. A failed attempt cannot
leave an accepted prefix behind. Preserve the existing contiguous
publication for a uniform batch. Compare going to the writer on the
first conflict, resolving each port just once, extending coverage for a
whole set and acquiring the caller first.
