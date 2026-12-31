# C8 native user coroutines

## Goal and boundaries

Use C++26 stackless coroutines to express asynchronous control flow on
the existing per-thread submission and completion rings. Start with
multi-step clients, shell foreground jobs and service continuations.
Leave durable state explicit. The supervisor owns job identity, lifecycle
policy and restart limits. The serial service owns the input queue and
interrupt acknowledgement. The filesystem owns its publication boundary.
A coroutine must never keep a mutable store view, queue slot or lock over
a suspension.

Dependency direction is application → typed client → task and IPC
awaitables → EventLoop → native ABI. The low-level event loop does not
include a coroutine header. The kernel knows only tickets and events.
Keep batching, one-way posts and explicit polling available independently.
Avoid a global registry, a worker thread, an unbounded ready list or an
allocation per message.

## Ownership and invariants

- The current user thread lends one executor its ring pair. A scoped
  binding owns the thread-local pointer and restores it on return.
  Reject re-entry or a second consumer of those rings. Task affinity
  follows thread identity across CPU migration. A fork gets a new ring
  identity. It cannot resume its parent's continuations.
- A move-only `Task<Result<T>>` owns a lazy coroutine frame. A bounded
  arena supplies aligned frames and reports exhaustion through the
  promise's allocation-failure return object. Check maximum size, slot
  reuse and deallocation of a never-started child. Measure actual frame
  sizes and stack/TLS cost. Leave idle threads free of a large fixed
  arena. No exceptions or heap fallback are required.
- Keep children inside a scope. A waiting parent owns the join and the
  result. A race cancels losing children and drains their outstanding
  requests before releasing their captures. No detached frames. Ensure
  each final suspension has a single consumer and the ready queue holds
  no references after destruction. Bound callback depth and service new
  CQ entries fairly alongside runnable work.
- Bind a pending operation to the complete submission ticket. Cookies may
  repeat. The executor owns dispatch until a terminal event is consumed.
  Keep the ticket until withdrawal, reply or peer teardown has completed.
  Cancellation of an unsubmitted entry must still flush it. A missing
  cancellation target may already have a response in the CQ. A timeout
  must leave no stale event to satisfy the next request. Close unclaimed
  handles once. Route unrelated notifications, interrupts and service
  requests to their owner.
- Absolute deadlines cover admission, retries and completion. Wait for
  the nearest deadline only after draining ready work and submitting
  outstanding entries. Propagate cancellation to children. Bound both
  task count and pending requests. A full queue must preserve accepted
  work and report pressure or wait for credit without spinning.

## Sequence and acceptance

1. **Frames and joins.** Validate hosted and freestanding code generation,
   move and result semantics, nested calls, scope cancellation, exhaustion
   and deterministic cleanup. Test overruns and failed admissions with
   sanitizers. Quantify storage and instruction costs.
2. **IPC driver.** Use the existing EventLoop contract with a scripted
   transport in host tests. Exercise out-of-order and duplicate cookies,
   wrap, late replies, inline completion, full rings, peer loss, deadline
   races, nested cancellation and notifications. Check real guest rings
   under migration and independent executors on several threads.
3. **Clients and shell.** Replace hand-written continuation tracking where
   a task can own the entire operation. Race an exit against a terminal
   watch, drain the losing side, recover after a serial restart and keep
   Ctrl+C scoped to the correct job. Preserve the recovery console when
   either optional service is absent.
4. **Services.** Compare a resumable service operation with the original
   bounded event pump. Keep request parsing and business policy separate
   from waiting. Preserve reply ownership across backpressure, driver
   restart, filesystem reattachment and orderly shutdown.
5. **Rollout.** Compare immediate and batched low-level calls, coroutine
   clients and a real service mix under pinned KVM. Vary depth, fan-in
   and CPU count. Measure throughput, p50/p95/p99, peak frames, allocations,
   kernel entries and cancellation drain time. Inject failures at admission,
   after transfer and before delivery. Check return to the warm resource
   counts and review each decision against the [historical baselines](../benchmarks/baselines.md).
   Keep the simpler path when the task abstraction adds work without
   simplifying a real continuation.

## Agent handoff

C8 follows the kernel coordination and user heap checkpoints. Prototype the
language and lifecycle contracts independently of production guest changes.
