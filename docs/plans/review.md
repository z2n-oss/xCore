# Test and architecture review

This review records the state at `0a7a89f`, between P0.5 and P0.6.
See the subsequent [capacity work](capacity.md) for the selection
and the [integration study](../benchmarks/coordination/integration/README.md)
for the first release's remaining performance costs.

## Scope and order

1. Preserve project data on persistent storage and check the archive
   against the originals. Keep published evidence and unseen validation
   inputs separate.
2. Inventory the host contracts, guest programs, QEMU scenarios,
   benchmark checks and offline analysis tests. Trace the actual assertion
   or failure each protects. Remove obsolete, vacuous and repeated work.
   Keep different failure boundaries, concurrent schedules, cold and warm
   behavior, resource return, and independently measured workloads.
3. Trace production ownership and asynchronous progress from entry to
   completion, including failure and rollback. Check benchmark coupling
   and distinguish instruction or hardware constraints from policy.
   Preserve measured mechanisms unless a controlled comparison supports
   removal.
4. Check affected contracts on the host and with KVM, verify offline
   analysis and lint, then check temporary storage again. Keep evidence
   local and record any remaining risks and follow-up work.

## Host model boundaries

The current ownership test exercised both the old fixed frame map and
the active sparse bands. The repeated fixed-map loop and its unused
batch interface were removed. `frames-bench/frames` retains its reference
model, atomic interleavings, cache handoff and cross-arena checks.
`ownership/rollback` now checks empty and single-arena returns against
the active implementation alongside concurrent sparse and mixed returns.
Fixed-capacity frame and ready models moved from the kernel into
`bench/frames` and `bench/sched`. The guest dependency check now examines
kernel source files as well as headers and rejects runtime dependencies
on guest test programs. All three affected host checks passed, including
`scheduler-bench/scheduler`.

## Production and diagnostic boundaries

The scheduler owns its current address-space pointer. Other CPUs observe
the residency protocol for revocation and shootdown. Remove the boot-wide
user high-water scan and check pinned workers, preemption, TLS and
per-CPU progress instead. Keep overlapping snapshot walks observable in
the lock diagnostic build only. Reject missing or impossible counts.
Require overlap on KVM. Compare the two changes separately, together
with the old statistics layout, then in a fully rebuilt release.

The ordinary kernel lost 144 bytes of text. The eight-CPU KVM test
completed both 65,536-increment passes with 264 TLS destructors per
pass. In a separate four-CPU guest the diagnostic probe observed four
overlapping snapshot walks. It excludes copies into another root during
fork. The shared counter can affect profile costs. Only the ordinary
images supply timing samples.

### Provisional KVM evidence

The [paired measurements](../benchmarks/coordination/diagnostics.csv)
remain outside the accepted performance ledger. In the fixed-ABI series
`noroot` removes the CPU scan, `nowalk` drops the snapshot observer and
`neither` removes both.
Each pair used the same host driver, CPU pinning and firmware. Each
boot contributed nine observations after warmup. The isolation series
kept the old user archive and statistics layout across all four
combinations of the two observers. A second series compared the
complete releases at this step, before further test cleanup.

| Workload | vCPUs | Remove both, same ABI | Rebuild both sides of the ABI |
| --- | --- | ---: | ---: |
| Cross-CPU IPC rate | 2 / 4 / 8 | −1.4 / −0.7 / +0.7% | −3.0 / +1.0 / +1.7% |
| Cross-CPU IPC p99 | 2 / 4 / 8 | +1.3 / +11.8 / −2.2% | +4.5 / −23.3 / −1.4% |
| Echo + tmpfs elapsed | 2 / 4 / 8 | −0.8 / −5.7 / −6.1% | −1.0 / −6.2 / −5.6% |
| Parallel snapshot elapsed | 2 / 4 / 8 | −0.5 / +1.2 / −0.1% | +0.3 / +25.7 / +0.2% |

Percentages compare pooled medians over six isolation pairs and four
release pairs. Smaller elapsed times and tails are better. On four
CPUs the release snapshot median grew from 6,884,849 to 8,656,908
guest TSC ticks. All four boot pairs worsened. Counter removal alone
has a much smaller effect. The release also changes user binaries and
layout. The cause remains open. Cross-CPU p99 changed direction.
The mixed thread workload lost 11.0% throughput on four CPUs (two of
four pairs). Five-CPU variable-width IPC lost 4.4% (three of four).
Echo + tmpfs improved in every four- and eight-CPU pair, still 3.3%
and 2.7% slower than the corresponding earlier ledger best. Preserve
these observations for the next performance review. No tuning or
baseline promotion follows from this pass.

## Test cleanup criteria

- Keep the active registry publication check meaningful even if readers
  lose the first scheduling race. Cover newly published pages and the
  original stable address without reading mutable task identities.
- Keep cold initialization and repeated reclamation as distinct checks.
  Measure progress since the previous round. Retain explicit quota,
  reuse, fault and racing fork scenarios.
- Use the same validation for the same workload across system tests and
  both measurement drivers. Match exact fields within the intended row.
  Check negative examples and replay archived output independently of KVM.
- Keep latency collection outside correctness decisions. Preserve archived
  formats in offline readers and verify that new samples remain comparable.

## Coverage decisions

The [test matrix](../verification.md) covers the host contracts, candidate
checks, QEMU images, service and failure fixtures. The registry readers
must visit all 131,075 cells even when the writer finishes early.
`forktest` retains a checked isolation transaction and the actual races.
Repeating isolation 32 more times tested neither the launch budget nor
identity reuse. Those have dedicated cases. Two successive rounds now
check their own progress. The migration counts also apply to the nine-CPU
guest. Command parsing checks complete fields on the intended row.

Both host drivers now use the same commands and checks. The lock driver
keeps its separate report and warmup rules. Offline replay covered all 36
measured commands, 284 valid reports and four malformed examples. The
two guest percentile sorts now use the same in-place nearest-rank helper.
The volume scenario runs one full measurement. Historical three-sample
results remain available. The 21 Python checks cover the ledger, archive
formats, trace replay and malformed input. The comparison tool rejects
a profile outside the independent verifier's grid before booting QEMU.

## Kernel simplification criteria

Keep the selected red-black range index, its packed inline leaf and the
published partitioned sparse page index. Remove alternative algorithms
reachable only through old host comparisons from kernel templates.
Retain rollback and structural checks against live implementations.
Use the archived point of comparison for a historical rerun. Check the
compiled executable sections before scheduling more guest work. This step
does not change admission, queue ownership, polling or retry policies.

The range and page cleanup retired the AVL variant, stepped inline
search and split-leaf implementation. The latter was instantiated only
in the host comparison. The registry and dense mapping code now depend
on a radix index, and the shared object chooses its sparse representation.
The selected page and range layouts remain unchanged. The normal, trace
and lock kernels had identical program headers and loadable bytes across
this change. The ELF symbol data changed. Range and page checks, registry,
IPC and ownership passed. ASan, UBSan and leak checks covered both index
suites, ownership and registry. TSan covered ownership and registry.
All ten KVM system scenarios passed with the revised output checks,
and the separate overlap diagnostic passed. Volume and overlap both
passed again after the driver changes.
`xmake lint` covered 172 files. The standalone check compiled 124 headers.

## Evidence retention

Of 464 tracked CSVs at the start of the review, 407 served direct
documentation links or ledger reads. The other 57 required a review
of the corresponding reports. Keep supporting profile and handoff
tables, including switch counts used by the cross-process rotation
study, and the original and independent acceptance traces. Remove six
per-lane exports for superseded intermediate designs. The independent
decoder checked the reported work, retry counts, partial progress,
fairness and worst-lane p99 against the recorded lane data for
11,097 timed runs in 1,233 boots. Historical summaries and all 340
ledger entries stay available. The old exports remain in `c034a0a`.
The full history query produced identical bytes before and after the
removals, including a run that read image and driver bytes directly
from the local checkpoint.

## Architecture findings

The [review at `f85044d`](../kernel-review.md) separates writer
serialization from participant drain. It identifies the shared endpoint,
device delivery and deadline clock as remaining coupling points.
The [C3 review criteria](concurrency.md#review-and-acceptance)
and [ownership study](../benchmarks/coordination/ownership/README.md#removing-the-common-writer)
record how the shared writer was subsequently retired.

## Agent handoff

Local evidence lives under `diagnostics/` in
`artifacts/benchmarks/checkpoints/20270101T120323Z/review.tar.zst`.
`analysis/combined.txt` covers 240 isolation boots, including two
orders for the single-process table check. `analysis/shipping.report`
covers 144 verified boots. `analysis/pending.csv` compares them with
previous and historical results. `offgrid/` preserves 24 extra profile B
boots outside the designated 3/5/7 CPU grid. They are excluded. See
`plan.md` for the inputs, controls and capture paths.

The local recovery supplement is
`artifacts/benchmarks/checkpoints/20270101T120323Z/tmp-recovery/`.
All 5,008 temporary files matched the archive and their hashes before
removal. The manifest covers 1,835 CSVs. A content comparison found
no second copy of 15 CSVs, one
trace and one stats file among working sources, docs, release products
and unsealed experiment directories. See the local README and
`matches.tsv` for the search boundaries. The data includes historical
inputs and trial builds. It has no bearing on which stages qualify for
the performance ledger. The earlier checkpoint is unchanged.
