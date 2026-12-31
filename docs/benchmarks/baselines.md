# Performance baselines

Each checkpoint keeps its measurements, including the ones it did not
improve. Compare a candidate with both its predecessor and the best
comparable earlier result for each workload, CPU count and metric.
A high request rate and a short p99 from different builds are two
separate targets. They may never have occurred together.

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

## Investigations

- [U9 service and IPC regressions](regressions/README.md) cover the
  stabilized system against K6, including the mixed Echo and tmpfs case.
- [Scheduling coordination](coordination/README.md) measures unrelated
  work sharing the scheduling admission protocol.
