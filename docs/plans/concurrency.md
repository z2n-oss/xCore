# Coordination and concurrency experiments

## Objective

Continue directly after the [stabilization checkpoints](stabilization.md).
First replace the system-wide scheduling admission protocol. Then reduce
synchronous work and data movement at the boundaries between CPU, process,
endpoint, VM and service owners. Preserve the [behavioral specification](../specs/xcore.md).
The baseline ABI is private. When the shape of an object or operation
changes, migrate all consumers and tests together. Remove superseded paths.

## Method

Begin with an audit of each transfer and blocking point. For each candidate,
state what owns the data before and after the operation, when it becomes
visible, how the last reader leaves and who reclaims it. Distinguish a
measured delay from a possible cost inferred from the source. Prefer a
simple uncontended path, explicit handoff, bounded work per interrupt and
batching at ownership boundaries. Where a lock is still useful, document
its order and prove that a holder never waits for the caller it excludes.

Use the same release images and workload drivers on pinned KVM CPUs.
Separate instrumentation from normal throughput and latency. Compare
2, 4 and 8 vCPUs using paired boots in opposite orders. Check p50, p95
and p99 per operation or batch, throughput, failed claims, wait cycles
and held cycles. Include a lightly loaded service, saturating traffic,
many independent destinations and one shared destination. Record the
affected controls and rejected candidates as well as gains. Recheck any
repeatable losses against boot variation and code layout. Use KVM for
all development runs and reuse results for byte-identical builds with
unchanged inputs. Keep the tracked CSVs, command lines and summary
sufficient to inspect a decision without the chat.

## Steps

A step can take several commits. Give every candidate a separate build
identity and rollback point. A correctness failure stops that experiment.
Keep failure evidence and retest the repair before measuring again.

### Global coordination first

- [ ] **C1. Audit and baseline.** Trace every exclusive ticket and read-side
  admission to the data it protects. Include remote posts, deferred IRQs,
  handle lookup, process creation, stop, migration, replies, address waits,
  faults and collection. Measure coordination separately from VM, route,
  handle and word locks. Identify hidden scans and cache lines that writers
  share despite independent targets.
- [ ] **C2. Coordination candidates.** Compare the current gate with scoped
  admission, owner-directed posts and deferred retirement. Define a protocol
  for unpublishing an endpoint or task, rejecting new references, resolving
  in-flight work and reusing stable slots. Establish a single linearization
  point for each transition. Keep unrelated CPU-local work independent while
  a lifecycle operation waits. Exercise progress with a delayed owner and
  a concurrent teardown. Check the model with host threads and TSan.
- [ ] **C3. Task lifetime and scheduling.** Apply the selected design to
  control, local dispatch, migration, affinity changes, joins, child waits,
  exits and reclamation. Replace shared writes with CPU-owned accounting and
  coalesced notifications where profitable. Test stop racing final departure,
  queues and stale timer entries. Profile mixed scheduling, spawn and retire
  traffic beside IPC. Remove obsolete global coordination code.

### Kernel follow-through

- [ ] **C4. Endpoint and IPC.** Establish explicit ownership of listener
  publication, queue cells, reply credits and attachments. Compare current
  paired claims with independent receiver admission, single-owner drains
  and batched handoff. Cover many clients, multiple receivers, queued
  grants, revoked tokens and simultaneous shutdown. Inspect repeated
  message copies, zeroing, scans and fixed polling. Compare adaptive
  polling with fixed and disabled controls for local and remote peers.
- [ ] **C5. VM and reclamation.** Audit pressure, pool contention, shared
  object publication, page-table mutation, COW and the last-reference
  path. Compare bounded per-owner caches and batch retirement. Only reuse
  translations and frames after the last relevant acknowledgement or
  departure. Quantify TLB target count, flush granularity, IPI volume,
  waiting time, memory footprint and idle cost. Test return to the
  baseline after peak pressure, failed allocation, concurrent unmap and
  address-space destruction.
- [ ] **C6. IRQ and clock.** Separate interrupt acknowledgement and
  delivery from unrelated scheduling work. Test revocation and masked
  pending events during driver restart. Separate monotonic time reading,
  deadline precision and preemption policy. Compare periodic timing with
  higher-resolution reads and per-CPU event programming. Validate CPU
  migration, time wrap, missed deadlines, idle wake frequency, early
  completion and actual wake latency against an independent reference.
  Keep a tested fallback for the emulated CPU.

### User space and end-to-end review

- [ ] **C7. User audit and heap.** Inventory process-wide locks, blocking
  calls, implicit ownership, scans, redundant copies and repeated ring
  entries. Compare contention under same-thread and cross-thread frees,
  affinity changes, bursts, fragmentation and idle reuse. Check fork
  with active siblings, error unwinding, TLS teardown and page return.
- [ ] **C8. Runtime and service concurrency.** Compare bounded in-flight
  requests and worker or owner models for serial, tmpfs and supervision.
  Remove avoidable synchronous round trips. Group reads and writes without
  changing file publication or error semantics. Check responsiveness of
  the recovery console, deadlines, late replies, interrupts and retained
  storage during failures. Measure service throughput and tail latency.
- [ ] **C9. Combined review.** Run sustained mixes of CPU work, short-lived
  tasks, memory edits, grants and real service traffic. Inject service
  failures while clients make progress. Verify no leaked frames, slots,
  grants, outstanding calls or abandoned replies. Compare representative
  workloads with both the stabilized baseline and the preceding best
  candidate. Re-read the final ownership graph, remove redundant variants,
  run relevant lint, sanitizer and KVM checks and record residual trade-offs.

## Verification for coding agents

| Check | Result |
| --- | --- |
| Entry | The [stabilization log](stabilization.md#verification) records the starting architecture. C1 starts from the integrated user and kernel checkpoint. |

## Agent handoff

Complete the stabilization checkpoints, then proceed immediately with C1.
Carry the control binaries and raw data forward. Keep routine commits local.
