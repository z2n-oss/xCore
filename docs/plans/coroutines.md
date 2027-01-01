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

C8 follows the kernel coordination and user heap checkpoints. The
[results](#integration-checkpoint-for-coding-agents) describe the selection
and its scope.

### First implementation contract

Run one bounded scope on the calling thread. A lazy root owns either one
awaited child or a pair. A pair joins both children, can stop the sibling
on first completion, or can stop a monitor when its principal completes.
The third option covers a terminal watch which can send an interrupt
and finish before the application actually exits. Children resume through
a FIFO and drain before their parent can leave the await expression.
Scope cancellation takes precedence over a pending status. An individual
timeout can still be handled inside the enclosing task.

Use an in-place message exchange. Its suspended frame owns the buffer
until the exact response arrives. Submit through EventLoop without
changing the ABI. Leave ordinary notifications and inbound requests with
the caller's event handler, passing an owning grant. Start with a bounded
list of outstanding operations and one bit per available arena slot.
Compare the driver with the explicit ring API before widening adoption.
Stop after a functional pass, a direct comparison, correction of any
repeatable loss and an independent check. Keep benchmarks out of the
runtime's ownership and scheduling decisions.

## Integration checkpoint for coding agents

The [executor and ring driver](../specs/runtime.md#asynchronous-scopes)
are integrated. The shell now uses a primary job with a terminal
monitor. The probe awaits independent checks. The active executor
refuses a fork. Each thread still has a separate pair of rings.
[Measurements](../benchmarks/coordination/tasks/README.md) support this
limited adoption. Keep durable server state and high-rate batches explicit.
The scripted driver checks cancellation, pressure, oversized and
over-aligned frames, missing cancellation targets, interrupted controls
and an exact-deadline completion. The KVM drain case also checks transferred
grants across migration. The ABI and kernel are unchanged.

### Service follow-up

Review the operations before adding workers. Serial has one device,
one edge acknowledgement path and ordered output. Its queue already
groups writes. The manager has one publisher for its recovery journal.
The file service publishes a single record for each edit. Splitting
these owners would impose serialization at the same commit points.
Check a client-side batch before adding synchronization or threads.

- Return a bounded group of directory entries per reply. Resolve the
  directory once per group. Keep the external cursor wide enough for the
  archive. Preserve slot order, validation after reattachment and the
  end marker. Batch the corresponding console output.
- Compare reading the next file block concurrently with the previous
  terminal write. Preserve binary detection, line endings and errors.
  Never expose a borrowed store view across a suspension. Keep every
  file mutation as one publication and retain the direct server loop.
- Measure pinned KVM command latency and request count for a short file,
  the whole license and a boot directory. Verify exact contents, queued
  input and restart. Check a second path where command costs change
  consistently. Stop after one comparison and one correction. Remove
  an optional pipeline if the extra state has no general value.

[The comparison](../benchmarks/coordination/tasks/README.md#directory-and-console-work)
retains batched directory replies and the existing terminal driver.
The transfer of a file to the UART stays sequential. No worker pool,
new shared index or change to file mutation ownership was needed.
