# Performance baselines

The [command study](system/coreutils.md) compares shell builtins,
independent executables and open replies with metadata. Its serial
round trips include echo and scheduling. Keep them separate from
in-process storage and IPC rates.

The [ext2 root study](storage/root.md) records authenticated file I/O,
mixed owners, checkpoint latency and allocation traffic under KVM.
The [FAT32 chain study](storage/README.md) retains the original walk and
verified-prefix results for native file access on four KVM CPUs. Compare
matching inputs and mount order. Keep small writes and reverse traversal
as separate controls.

Each checkpoint keeps its measurements, including the ones it did not
improve. Compare a candidate with both its predecessor and the best
comparable earlier result for each workload, CPU count and metric.
A high request rate and a short p99 from different builds are two
separate targets. They may never have occurred together.

The [credential study](subjects.md) preserves the original binaries as
controls for the first subject snapshot implementation. It reports
short-batch and mixed costs alongside the earlier bests. Its builds are
isolated from the parallel storage work.

## Measurement policy

1. Archive a release image, source revision and patch, driver, placement
   and inputs before changing a hot path. Keep the [capture and comparison
   commands](stabilization/README.md#comparing-two-builds) with the data.
   Confirm matching artifacts with SHA-256 or a byte comparison. Reuse
   unchanged correctness checks. Include a previous image in a new timing
   series only as a control for changed work.
2. Keep the workload constant. Pair boots on the same host and reverse
   their order. Pin the guest CPUs. Distinguish independent pairs, a
   shared destination and interference with unrelated work. Record the
   host topology, especially hardware threads sharing one physical core.
   Keep instrumentation out of the timing build. Keep incompatible
   input sizes, placements and semantics in separate series.
3. Use the median of all measured iterations of an eligible series.
   Show the number of boots and the distribution of boot medians.
   A p99 column records each run's own percentile. A median of those
   values is a typical run's p99. Preserve the samples, failure logs,
   resource checks and rejected alternatives. Single-boot results can
   motivate an experiment. Confirm them before using them as a target.
4. Check throughput and tails independently. A consistent loss across
   pairs is a reason to bisect the responsible change, even when the
   overall average improved. Check for multiple timing modes, placement
   effects and changes in work completed. Separate code evidence, host
   microbenchmarks and guest measurements. A plausible mechanism still
   needs a controlled experiment.
5. Try a smaller implementation and measure again. Close the issue only
   after verifying recovery or documenting a necessary trade-off, the
   measured benefit, the remaining cost and the attempted alternatives.
   An unexplained recurring loss stays open. A noisy series is inconclusive.

## Independent validation and deletion

Apply [ADR-0011](../adrs/0011-simplicity.md) throughout a stage.
Before measuring, describe the work that should disappear and the
invariant that allows its removal. For each new cache, predictor,
synchronization primitive and specialized path, compare with the same
build minus that mechanism. Keep the common implementation as a control.
Include a zero or immediate-fallback control for optional spinning.
Count retries, useful wakeups and waiting time. A lower hit count can
be preferable if it leaves CPU time for the producer.

Review removal with the same care as addition. Keep the working version
as a paired control. Identify which data structure, computation, copy
or ownership transfer explains a repeatable loss. Check the mechanism
against counters or an independent implementation. Keep a justified
optimization when removing it has a material general cost. A useful
example is [bounded retry and polling](coordination/simplification.md).
Selecting a constant from the fastest point of a sweep gives no
evidence that it will generalize.

Separate discovery workloads from acceptance. Freeze independent
inputs and expected checks before selecting a design. Reserve different
batch sizes, concurrency, contention, placement and traffic distributions
for validation. Run the fixed candidate and controls with the same
inputs. Publish all results. Once results guide a revision, use those
cases as regression tests and reserve fresh validation cases. Avoid a
new tuning cycle on a single unusual result.

For each phase report rates, p50 and tail latency, the slowest lane and
minimum progress, resource use and return, and CPU or lock costs. State
what the measurements cannot show. Compare extra mutable state, branches,
duplicated checks and rollback paths. Prefer the simpler candidate when
differences are comparable to run variability. Keep earlier peaks as
evidence and record any repeatable loss and its cause separately.

End the stage by tracing production callers and ownership. Remove dead
configuration, test-only operations, historical fallbacks and redundant
state. Review locking and cleanup once more on the resulting code.
Record the decision, verification and residual risks in the stage log.

## Investigations

- [U9 service and IPC regressions](regressions/README.md) cover the
  stabilized system against K6, including the mixed Echo and tmpfs case.
- [Scheduling coordination](coordination/README.md) measures unrelated
  work sharing the scheduling admission protocol.

## Local storage

Track tables that support published claims and the history query. Keep
active images, experimental patches and private validation inputs under
`artifacts/benchmarks/`. A scratch checkout is disposable after its source
revision, delta, results and recovery path have been verified. Delete obsolete
generated detail after checking the retained observations against it.
Use `cloc --vcs=git` for a source inventory.

The history command works from a clean checkout. Optional artifact
verification reads local images first. For cold captures it streams
`checkpoints/*/experiments.tar.zst` with Python 3.14 or newer. It hashes
the original image and driver bytes without restoring the tree. Use
the explicit zstd reader to bound output per read on highly compressible
image archives. When packaging captures, store every registered image
and driver as a regular member. Use `tar --sparse --hard-dereference`
so each path can also be recovered independently.
To recover one experiment, choose an empty destination and extract the
member named in the stage registry. For example, from the checkout root
with `dest` set to that directory, run

```sh
snapshot=artifacts/benchmarks/checkpoints/20261231T130920Z
(cd "$snapshot" && sha256sum --check SHA256SUMS)
tar --zstd -xf "$snapshot/experiments.tar.zst" -C "$dest" artifacts/benchmarks/concurrency/cpuids
```

## Querying the ledger

Run from the repository root. No VM or third-party Python package is
required. The [stage registry](history/stages.csv) identifies the
source table, selected variant, revision, local capture, release volume
and driver for each entry. For an experimental build the revision can
pair the source commit with the short SHA-256 of its archived patch.
Keep rows in measurement order. The
[earlier inventory](history/early.csv) includes older single boots,
controls, profiles, repeated data and differences in placement.

```sh
# Best recorded rate and batch p99, with each result's own source stage
python3 scripts/baselines.py --workload cross grants --metric rpc_per_gtsc p99
# Every stage that has a comparable result for this case
python3 scripts/baselines.py --history --workload streams --cpus 8
# Keep the slowest lane visible beside aggregate throughput and tail latency
python3 scripts/baselines.py --history --workload lifegroup --metric min_progress lifetimes_per_gtsc p99
# Check a recorded stage, including boot-by-boot direction
python3 scripts/baselines.py --stage Fix --paired k6 --metric ipc_p99 wake_p99
# Inspect a candidate before deciding whether it belongs in the registry
python3 scripts/baselines.py --trial docs/benchmarks/coordination/tails quick \
  --paired unabridged --metric yield16_p99 wake_p99 p99
```

`previous` is the last accepted checkpoint that actually ran this case.
`prior_best` considers earlier accepted configurations and every archived
`reference`, including rejected candidates. A reference can improve a
single metric without replacing the current system.
The historical comparison includes only pinned KVM series with at least
two complete boots. A new workload can have a previous value before it
has a confirmed historical target. A candidate under review never changes
the registered baseline.

Percentages are changes in the raw metric. A positive value helps rates
and hurts times. `min_boot` and `max_boot` are the extremes of the boot
medians. `paired_losses` counts strictly worse boot medians against a
control **in the same export**. Matching letters in unrelated studies do
not define pairs. These counts are evidence for investigation. Multiple
timing modes can move the pooled median in the opposite direction.
Read the raw distributions before attributing a change.

Use `--verify-artifacts --history` on the benchmark host to check the
volume and driver hashes too. The original parking volume was recovered
from the archived comparisons. Its driver was rebuilt at `17295b0`.
The registry records the rebuilt driver for replay. Its historical
samples keep their published values. `Fix` is U9 with the queue, tmpfs
and byte routine changes. `Main` also contains the C1 workload and C2
identity publication. Source patches and per-boot logs remain in the
[local checkpoint](#local-storage) under their original paths.

## Earlier records

The 77 inventory entries map to the published CSVs. `recorded_at`
identifies the recording commit. A `|` separates alternatives and
`{boot}` expands to the recorded tag. An explicit selector such as
`run=2` filters the named column. The raw files below
`artifacts/benchmarks/` use `CAP` for `capability/`, `REC` for
`capbase-7b8ea7c/raw/` and `OLD` for the `xc-comparisons/` members of
`capbase-7b8ea7c/previous-comparisons.tar.gz`. Append `.csv` to a raw stem.
The companion checks archive contains the historical serial transcripts.

The fixed CPU order is `0,2,4,6,8,10,1,3`. A CPU mask, a suggested repeat
command and unknown affinities do not establish this placement. Earlier
`parallel` trials used a different launch protocol. The old
`ipc/fan-in.csv` measures shared Echo, while `system/ticket-locks.csv`
contains ordinary timings. The inventory marks 27 reused rows as
duplicates and one early stream result as tracked only. Leave such
results available for investigation outside the pooled ranking.
