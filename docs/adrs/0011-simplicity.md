# ADR-0011 — Keep performance changes simple and general

- **Decided on** 2026-12-31
- **Supersedes** None

## Context

An [IPC experiment](../benchmarks/coordination/scopes.md#full-workload-check-before-selection)
increased independent throughput and reduced several tail latencies.
The same change slowed four-CPU fan-in in every pair. A rule that
inferred a long wait from a prior request made small batches pay for
parking. The service contract says nothing about that arrival pattern.
Even a test can impose production cost when a diagnostic operation
changes the algorithm of a lock on the critical path.

## Decision

Keep the kernel and its clients small enough to reason about through
ownership, lifetime and a single contract for each operation. Start by
eliminating redundant work, shared mutation, serialization and copying.
Use C++ types and scoped owners to enforce transitions. Keep validation,
authority, publication, cancellation and cleanup common to fast and
fallback paths. Check immutable input once. Recheck state that can
actually change across a failed claim or a dropped guard.

Use benchmarks to locate bottlenecks and test an explanation. Choose
algorithms and representations that remove the underlying cost across
workloads. Never specialize production logic or fit constants to a
benchmark, CPU count, topology or traffic pattern. The actual
hardware capabilities, resource limits and current ownership still
govern correctness. Use the [measurement policy](../benchmarks/baselines.md)
before adding a cache, prediction, synchronization primitive or special
path. Remove one mechanism at a time. Show a repeatable benefit over
the simpler control and establish its cost elsewhere. Apply the same
standard to removing a working optimization. Keep a generally useful
mechanism when independent measurements show a material benefit. Favor
the simpler design when outcomes are comparable. Code size alone cannot
justify a regression. A spin, retry or poll budget needs a progress
argument, an exit path and evidence about useful work and wasted CPU.

Freeze the design before evaluating independent workloads. Preserve
the previous and historical best baselines. Compare throughput, latency
distributions, per-client progress, memory and CPU use, and the code and
states that need maintaining. Trace repeatable losses to work done,
data movement or synchronization. Test the proposed cause in isolation,
then verify a general fix under independent load.
Report any necessary compromise with the measured benefit, cost,
alternatives and affected workloads.

Measure frequency and data movement before promoting a worst-case
bound to a performance priority. A compact dense mask can be the right
representation even when a shared write on every notification is too
expensive. Separate representation, synchronization, ownership and
policy in the experiment. Model realistic population and growth,
including empty owners, delayed reclamation and high-water recovery.
Use local limits for bounded work. Keep system capacity independent.
Shortlist credible alternatives by operation semantics, expected
locality, lifetime and failure costs. Stop when the evidence supports
a decision and the remaining alternatives lack a concrete advantage.

Finish every stage with a review directed at deletion. Trace production
callers, remove obsolete paths and test-only mechanisms, collapse
duplicated decisions and reassess module boundaries. Record what was
removed, what remains necessary and any unresolved regressions.

## Alternatives

Keeping the fastest strategy for each observed workload needs a
classifier, more state and more failure cases. A single aggregate score
can hide starvation or a service regression. Preserve separate results
and prefer a generally effective implementation.

## Consequences

An experimental win can remain in the evidence archive without
entering the kernel. A simpler design may give up an isolated peak.
The cost must remain visible. A new use case can justify revisiting
the choice with fresh independent validation.
