# Native thread context

## Contract

The CRT owns the thread control block (TCB), the module template and the
lifetime of initialized C++ objects. The target is [source compatibility](libc.md).
The kernel sees an opaque user thread pointer and saves architectural
state at ownership transfers. It must never dereference the TCB, assume
a TLS offset or know whether a thread uses a heap or executor. Retain
the compiler's negative TLS offsets and the self pointer at FS:0. Keep
GS for CPU-local kernel entry. Keep the user ABI private.

## Sequence and acceptance

- [x] **T1 during C2, live registers.** Separate a no-competitor yield,
  removal of the second FS cache and reuse of live registers after a
  short poll. Prove continuity before suppressing a restore. Always
  publish complete state before another CPU can take it. Validate
  sentinel GPRs, x87, MXCSR, XMM, FS and TLS across mandatory waits,
  migration, preemption, fork, stop and slot reuse. Watch shared wake
  retries and tail latency alongside throughput.
- [x] **T2 alongside the scheduling experiments, hardware cost.** Compare
  unchanged and changed pointers through equal pairs of syscalls. Read
  FS:0 at the midpoint and again after restoring the real pointer, with
  no compiler TLS access between. Compare WRMSR against a correctly
  managed FSGSBASE candidate on capable KVM CPUs. Keep a CPUID-masked
  control. An enabled [FSGSBASE instruction set](https://docs.kernel.org/arch/x86/x86_64/fsgs.html)
  lets user code change both bases. Account for the user GS value held
  in IA32_KERNEL_GS_BASE by [SWAPGS](https://intel.github.io/SDM/instruction/SWAPGS.html),
  including a switch from idle, fork, and migration. Check the actual
  user FS when cloning or inspecting a live thread. Reject a local
  instruction win if the complete switch or trust contract regresses.
- [x] **T3 before C7, native TCB.** Compare out-of-line access, an
  inlined self-pointer load and constant-offset Clang `__seg_fs` loads.
  Keep the SQ and CQ addresses in one user-owned place. Require offsets
  derived from C++ layout, static assertions and disassembly of installed
  clients. Separate the raw kernel getter from the inline user view.
  Check startup, teardown, dynamic TLS, fork and C++ destructors. Measure
  views, empty polls, queued and direct IPC, and real service calls.
- [x] **T4 before C7, lifetime.** Compare independent mappings with a
  combined reservation of stack and opaque user storage, first-touch cost
  and the number of required pointer writes. Preserve stack guards, module
  alignment, zeroed TLS BSS and sparse commitment. Test failed creation,
  partial construction, exit without user teardown, join, process stop
  and fork while siblings run. Count faults, bytes, mappings and released
  pages. Require repeated create/run/join cycles to return to baseline.
- [x] **C7 and C8 integration.** Prefer ordinary `thread_local` bindings
  for a local allocator, [executor](coroutines.md) and future `errno`.
  Allocate no extension table or reserved per-thread arenas merely for
  future consumers. Register destructors only for live objects. Clear
  bindings at fork boundaries. The implemented fork wrapper refuses a
  call from an active executor. No sibling can resume its own scope
  in the child. [Heap checks](../benchmarks/coordination/heap/README.md)
  and [task checks](../benchmarks/coordination/tasks/README.md) cover
  cross-thread free, exhaustion, migration and cancellation.

Use the [paired KVM method](concurrency.md#performance-acceptance).
Apply the [deletion review](../adrs/0011-simplicity.md) before adopting
a new instruction path, cache, TCB field or mapping strategy. Keep the
compiler contract separate from optional runtime conveniences.
Measure one variable per comparison, with identical guest workloads
and CPU placement. Report per-call distributions separately from tight
loops, switch batches and end-to-end IPC or lifecycle rates. Keep layout
controls when a result varies by boot. Archive both selected and rejected
candidates, their inputs, and any unresolved losses.

## Verification for coding agents

- T4. [Worker lifetime and range removal](../benchmarks/coordination/threads/README.md#worker-storage-and-reclamation)
  cover the selected reservation, WRFSBASE, masked control, raw exits,
  join cost, detached ranges, service variation and independent traces.
  Keep `LifeTLS` and `LifeMix` as references during integration.

- T3. [Prefix measurements](../benchmarks/coordination/threads/README.md)
  isolate the getter, self-pointer view and direct segment loads. Fixed
  hoisting in the 4,096-operation loop. The selected image passed the
  volume, SMP, population and loader checks plus the host service and
  IPC contracts. Recheck shared receivers during T4.

- T1. [Yield, reuse and placement](../benchmarks/coordination/README.md)
  and [the return token](../benchmarks/coordination/thread.md) isolate
  the notification line and mixed IPC regressions. Restrict register
  reuse to address waits. New KVM checks exercise 512 mandatory waits.
  The local scheduler passed release, TSan and ASan with UBSan and leak
  checks. Two- and eight-CPU system checks passed on the selected
  placement protocol. The by-value token passed eight-CPU SMP.
- T2 screening. The [hardware trials](../benchmarks/coordination/thread.md)
  used one archive per comparison. Both experimental GS paths passed
  direct FS and GS manipulation across eight-CPU KVM scheduling and fork.
  The masked two-CPU KVM control passed with the instructions disabled.
  Keep the decision separate from the user TCB experiment.

- T2 selection. [144 paired boots](../benchmarks/coordination/thread.md#selected-cpu-policy)
  use the selected by-value ID. Keep FSGSBASE on capable systems.
  Both feature modes passed KVM SMP. Preserve the masked image and
  isolate the remaining overhead of forced shared wakes in C2.

- ELF alignment prerequisite. A relocated local-exec template with 8 KiB
  alignment and a 4 KiB bias reproduced a 4 KiB displacement between the
  linked and computed offsets. Include nonempty TLS alignment in the shared
  ELF image plan. The SMP test now links a PIE with 4 KiB load segments and
  an 8 KiB TLS alignment. Its template starts at residue 4 KiB. The host
  contract passed in release, TSan and ASan with UBSan and leak detection.
  KVM loader and eight-CPU SMP passed.
