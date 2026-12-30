# ADR-0005 — Serialize kernel transitions and run users in parallel

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

[xCore](../specs/xcore.md) needs actual multiprocessor execution, thread affinity
and safe memory reclamation. Kernel code handling a trap must avoid sleeping
while another CPU is waiting for a kernel resource.

## Decision

Every processor has an interrupt stack, TSS, local APIC timer and current
thread. A trap from user space switches to a supervisor root and publishes
that the old user translation is inactive before acquiring a fair ticket lock.
The lock protects short kernel operations and scheduling. Blocking records
the requested wait in the thread and transfers the CPU to another context.

Schedule the oldest eligible runnable thread at each quantum. Continue the
current thread after a nonblocking call if eligible. Idle processors wait for
interrupts. A cross-CPU wake targets an idle eligible CPU. For unmapping, force
any other user of the same address space into a trap and wait for it to drop
the root. Release page tables only after the last executing thread detaches.

## Alternatives

One processor would avoid concurrent reclamation but miss the SMP goal.
Independent queue, object and translation locks could reduce contention at
higher CPU counts but would add lock ordering and lifetime dependencies.

## Consequences

User work executes in parallel and mapping teardown has a single ordering
point. Contended kernel work scales poorly. The current fixed-size runnable
scan and page allocation under the lock need profiling before larger workloads.
Keep benchmarks and resource checks with the implementation.
