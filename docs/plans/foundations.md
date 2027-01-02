# Runtime foundations after 0.1.0

Continue from `3151ab1`. Preserve the [C9 images, measurements and
open costs](../benchmarks/coordination/integration/README.md#release-comparison).
Reuse the [CPU placement](../benchmarks/coordination/placement/README.md)
and [word queue](../benchmarks/coordination/waits/README.md) conclusions.
No new CPU selection or wait index tournament is planned.

## Implementation order

The [resource plan](resources.md) takes priority over libc file
integration. The [hosted audit](hosted-audit.md) runs alongside it.
Retain prepared candidates outside release targets until their gates pass.

1. **F1** records target constraints and the existing code and build costs.
   **F2** separates bounded text, formatting and output. **F3** selects
   diagnostic severity at build time. Use the resulting writer for
   freestanding diagnostics. Do not put a second format parser in libc.
2. After F1, **A** (template and ownership audit), **K** (register state)
   and **H** (handles) have disjoint owners. Separate changes that would
   obscure performance attribution. Land each independently. Preserve
   working production fast paths until there is evidence about their cost.
3. Start [L1 and L2](libc.md) with the CRT and source interface. Share
   the existing startup, allocator and TLS. Use the K results when
   selecting target headers. Build L3 on that sysroot. H informs the
   descriptor and process boundaries in L4 and L6. L5 depends on runtime
   and toolchain support. Continue through the dependency graph, recording
   exact gaps when a feature needs another subsystem.
4. Check integration under KVM. Run only affected tests while changing
   one component. Finish with a check of both image formats, the source
   interface examples, independent workloads and the final ownership graph.

## C++ audit and text

- [x] [**F1**](../benchmarks/foundations/README.md) Inventory templates, inheritance, ownership transitions
  and numeric parameters across kernel, public library, users and
  tools. Probe installed libc++ using xmake target flags. Collect
  Clang time traces, stack usage, demangled LLVM symbols, text and
  read-only sections before stripping. Separate instantiation counts
  from emitted and retained functions.
- [x] [**F2**](../benchmarks/coordination/integration/formatting.md) Remove literal NTTPs. Give each text owner one bounded
  writer, independent of its storage size. Validate type, count, braces,
  supported format specs and limits during constant evaluation. Keep
  one rendering loop and preserve sign, prefix, padding and truncation
  semantics. Check exact fits, empty spans, embedded zeros, null strings
  and numeric limits. Compare output against a hosted implementation
  for the shared subset. Exercise a real serial line at the IPC boundary.
- [x] [**F3**](../specs/diagnostics.md) Separate severity, destinations and panic. Support all
  seven levels through xmake. Verify release and debug defaults,
  side effects and literal removal in discarded calls, positive output,
  early fault reports, driver recovery and panic with logs disabled.
- [x] [**A1**](../benchmarks/templates/README.md#a1) Audit `Pool`, `Registry`, `TaskStorage` and
  `TaskGuard::gather`. Separate storage geometry, permanent identity,
  ownership, gate coverage and scalar operations. Keep a static callback
  where removing it would force dispatch or defeat inlining of a short
  loop. Check pressure, ABA prevention, rollback and guard ordering.
  The first change keeps two static discovery scans. `TaskGuard` and
  `Participation` own the live set by composition. The IPC and
  quiescence contracts cover extension failure and duplicate owners.
  `TaskStorage` now derives the payload type from its cell. The vacancy
  word is independent of registry geometry. Growth and registry contracts
  pass. Keep the short cell lookup inline after measuring retirement.
- [x] [**A2**](../benchmarks/templates/README.md#a2) Review the ordered VMA operations, intrusive balancing,
  inline storage and promotion. Prefer composition. Check split,
  merge, gap queries, promotion and failed edits against reference
  models. Review service state, coroutine promises and host utilities
  under the same criteria. Preserve existing range selection evidence.
  The ordered links, red-black tree and inline leaf now compose. Check
  overlap before promoting a full leaf. Host ownership and rollback
  passed with the exclusive storage changes as well.

## Register state and library headers

- [x] [**K1**](../benchmarks/foundations/README.md#k1-integer-only-boundary) Verify the ordinary kernel, including its memory helpers,
  uses general registers. Check actual object code for implicit FP or
  vector instructions. Look at FSGSBASE and MSR paths, FPU owner,
  switch/fork, interrupt, CPU migration and poll returns. Keep the
  existing [TLS evidence](thread-context.md). Use a standard view where it fits an actual consumer. Test the
  borrowed writer under the same flags without forcing a span dependency.
- [x] [**K2**](../benchmarks/foundations/README.md#k2-the-price-of-a-vector-interval) Compare existing scalar memory operations with a separate
  SIMD unit in an isolated experiment. Include state transfers,
  alignment, hot and cold data, correctness and small control sizes.
  Assess frequency and legal use sites before adding any production
  kernel path. A user throughput number alone cannot justify kernel SIMD.
- [x] [**K3**](../adrs/0014-extended-state.md#k3-protocol-for-a-future-xsave-mode) Specify the common CPU feature mask, XCR0 negotiation,
  XSAVE storage lifetime, clean first use and fallback. Promotion needs
  user tests preserving each enabled component across preemption,
  migration, fork and exit plus explicit unavailable-feature coverage.
  The current request to plan extended state does not enable AVX by default.

## Capability review

| Operation | Present authority and commit boundary | Review |
| --- | --- | --- |
| Copy and transfer | A region grant retains the source. The receiving slot is private until delivery. | Attenuate rights, reject stale generations and test mixed batches and receiver death. |
| Move | No general consuming send. | Define rollback before offering the ABI. Avoid treating close after send as atomic move. |
| Mint and delegate | Launch policy creates restricted handles and badges. Manager authority is non-transitive. | Inspect system and port rights separately from memory grants. |
| Close | A process releases a local handle. Its last reference can retire an object. | Keep slot generations after shrinking. Check shared mappings separately. |
| Revoke | Device leases and endpoint bindings have explicit withdrawal rules. | Verify remote I/O permissions, late interrupts and outstanding replies. No global recall guarantee. |
| Inherit | Fork copies eligible grants with their original identities. | Check private reservations, excluded authority, concurrent close and late completion. |

- [x] [**H1**](../specs/capabilities.md) Trace the real call graph through fast batches, ordered
  fallback, construction, fork, close and exit. Verify the matrix.
  Decide whether a concrete consumer requires a process, thread or
  address-space grant. Require tests for any new grant.
- [x] [**H2**](../benchmarks/coordination/handles/README.md) Measure dense and sparse tables after a high-water peak.
  Distinguish ordinary lookup, free-space search, port teardown, fork
  and final release. Count visited groups, live objects, retained bytes,
  lock acquisition and queueing. Compare a general improvement on a
  fresh small table and an independent sparse pattern. Do not change
  bank selection to fit a CPU topology. The integrated IPC and rollback
  contracts passed along with KVM volume, requests and population.
  Child tables keep exact history for wholly vacant inherited segments.

## Acceptance and stop conditions

Follow [ADR-0011](../adrs/0011-simplicity.md). Take source and input
hashes. Count Clang front-end and template events separately from elapsed
build time. Use matched compiler flags, target modes and inputs. Report
optimization, inlining, symbol stripping and limitations of the metric.
For runtime work sample meaningful distributions on pinned KVM, including
a low-contention control and a different use case. Inspect throughput,
tail latency, progress, errors and memory after warm-up. Cite the prior
stage and historical best when comparable. A new workload gets a named
control. Do not infer causality from layout alone.

Run relevant host contracts with sanitizer coverage, freestanding
header checks, clang-format and clang-tidy, then affected KVM scenarios.
Reject a candidate for incorrect output, privilege expansion, register
loss, leaked resources, unbounded waits or incompatible rollback. A
repeatable speed loss gets a cause check, one general correction and
a confirmation on independent inputs. Stop optional trials if further
ideas lack a workload or a mechanism. Remove rejected production paths.
Reuse byte-identical builds with identical inputs. Record limitations
and leave experiments reproducible without holding back unrelated work.

## Agent handoff

Update each item with a commit or evidence link as it lands. Use
[the runtime plan](libc.md) for L1–L6. The original release, its
frozen ADRs and measured images are checkpoints. Ordinary commits
remain local until a new SemVer release is explicitly approved.
