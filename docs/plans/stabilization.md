# Architecture stabilization plan

## Objective

Make the ownership and lifetime of a task, an IPC request and a service
apparent from their interfaces. Preserve the [system contract](../specs/xcore.md)
and the [measured grant path](../benchmarks/README.md#grant-transfer).
A working serial driver and supervisor should suffice to repair a failed
service from the console. Keep the native ABI private to this development
tree. Keep the [libc boundary](libc.md) in view.

The starting point is `445d719`. A single kernel header defines process
lifetime, register state, mailboxes, hardware objects and the syscall
boundary. The scheduler also handles traps and word waits. In user space
one header combines wire operations, discovery and console I/O. The shell
depends on a successful probe of tmpfs and echo. These are the first
boundaries to change.

## Directory and dependency design

Group sources by the state they own and keep a few entry points at each
root. Place a private helper with its only consumer. Directory depth should
follow a real boundary. Avoid mirror hierarchies, forwarding headers, global
include directories for private implementations and a second build system.
Keep executable names and archive order independent of source paths.
Keep targets, toolchains, dependencies, packaging and the run/test hooks
in xmake. Use standalone Python or Bash for repeatable host checks and
multi-image comparisons. Keep the normal offline build independent of them.

| Area | Owns | Permitted dependencies |
| --- | --- | --- |
| `kernel/task` | Process and thread slots, exit, loader and control calls | Small device, capability, IPC and VM state headers. Forward declarations for reverse pointers. |
| `kernel/cap`, `kernel/ipc`, `kernel/device` | Typed slots and generation policy, delivery and reply credit, hardware leases respectively | ABI, indexes, locking primitives. Implementation files may borrow task state. No back edge from a state header to its owner. |
| `kernel/sched` | CPU placement, time, handoff, machine return and trap orchestration | Task and IPC operations, VM residency and architecture mechanisms. Other modules see a small scheduling interface. |
| `kernel/vm`, `kernel/index`, `kernel/arch` | Translation and allocation, data structures, processor support | Lower-level primitives. Keep service and scheduling policy out of machine code. |
| `include/xc` | Native contracts, small public C++ library, boot and executable formats | Freestanding dependencies only. Keep related format parsers together. |
| `user/protocol`, `user/client` | Per-service wire values and typed clients | Protocols use wire types. Clients use protocols, startup grants and events. Neither includes a server implementation. |
| `user/services`, `user/supervisor`, `user/shell` | Endpoint implementations, lifecycle policy and recovery console | Shared event primitives and protocols. Privileged policy stays in init. |
| `user/runtime`, `user/linker` | Startup, termination, allocator and native linking | Native interfaces, no implicit supervisor or file service dependency for startup. |
| User applications, guest tests and workloads | Programs with distinct purposes | Client contracts. Keep benchmarks separate from example programs and service code. |
| Host tests, QEMU drivers and recorded data | Contract fixtures, actual system scenarios and measurements | Public interfaces or explicit internal test seams. Group benchmark CSVs by subsystem and keep raw output outside the build tree. |

## Steps

Each checkbox is a rollback boundary. Within a step, split a mechanical
move from a semantic change. Record the result before proceeding. A later
step that needs a new interface must be reverted first. Keep these commits
local and preserve raw control images independently of the working tree.

### Source layout and kernel

- [x] **K1.** Move kernel subsystems and update xmake inputs, host targets
  and source links. Keep code and data layout constant. Compile production,
  lock and trace kernels and run host contracts and KVM.
- [x] **K2.** Remove `core.hpp`. Separate limits, syscall conversion,
  device, capability, port, queue, thread and process state. Keep a lifetime
  root for each embedded subobject. Check headers in isolation, inspect the
  include graph and repeat IPC, ownership, KVM and TCG checks.
- [x] **K3.** Isolate CPU-local storage, placement and ordered task
  admission from the register and address-space switch. Restore the FPU,
  FS base, root and I/O map before user return. Exercise migration,
  same-root reuse, stop while assigned, lease revocation and idle wakeup.
- [x] **K4.** Extract the clock, deadline handling and address waits. Share
  wake validation between local and ordered paths. Check expiration versus
  wake, time wrap, remapping, COW, migration and stale deadline tags.
- [x] **K5.** Separate IPC handoff and trap dispatch. Leave policy with the
  scheduler. Use a typed disposition for retry, block and resume. Reuse the
  frozen submissions after failed handoff. Test CPU state, fallback,
  disconnect, register-only calls and both delivery directions.
- [x] **K6.** Run the kernel checkpoint matrix below. Inspect call and
  cache costs for material regressions. Keep specialization only with a
  clear invariant and measured benefit.

### User services and runtime

- [x] **U1.** Make serial the only service prerequisite for the recovery
  shell. Allocate tmpfs backing on demand and retain it across replacements.
  Boot with optional units unavailable. Inspect and start them from the
  console, check replacement, file access and orderly shutdown on both
  accelerators. Preserve manifest validation and authority checks.
- [x] **U2.** Move user programs, runtime, host contracts and benchmark data
  into purpose-specific directories. Update xmake, links and verification
  commands. Compare archive contents and run tests before changing clients.
- [x] **U3.** Replace `protocol.hpp` with scoped operations, minimal wire
  data and client libraries. Keep numeric encodings explicit. Give service
  discovery one source for startup slots, roles and readiness. Verify that
  clients need no service internals and that disconnected services can
  rebind without replacing client handles.
- [x] **U4.** Give requests an explicit identity and terminal outcome.
  Distinguish local queuing, kernel acceptance, delivery, response,
  cancellation and disconnect. Bound deadlines across retries. Verify
  duplicate cookies, late replies, a full ring, grant ownership, timeout
  followed by a response and exactly one completion on cancellation.
- [x] **U5.** Keep the shell responsive to Ctrl+C during a foreground run.
  Bind stop authority to the current foreground job. Check natural exit
  racing interruption, queued input, a surviving background process, shell
  replacement and subsequent commands. Document the supported controls.
- [x] **U6.** Separate child tracking, service lookup, launch policy and
  pending control replies from supervisor transitions. Keep the state
  machine single-owner. Test restart limits, readiness, graceful and forced
  stop, periodic work, stale exits and reply cleanup.
- [x] **U7.** Separate tmpfs storage and reattachment from path operations
  and message handling. Check exhaustion, read-only boot content,
  replacement after acknowledged writes and empty state after a reboot.
- [x] **U8.** Separate CRT entry, TLS and exit responsibilities. Split
  allocator page ownership from block selection and synchronization.
  Exercise constructors, destructors, thread teardown, fork, alignment,
  allocation failure, repeated reuse and page return.
- [x] **U9.** Repeat the integrated matrix. Update the reader guides,
  decision records, current numbers and remaining limits.

### Request ownership checkpoints

1. Charge a mailbox grant at admission. Hide the reserved slot from
   ordinary lookup and fork. Publish at delivery or release on withdrawal.
   Compare ordered and claimed delivery, including a sibling CQ, the last
   usable generation and an anonymous listener that forks during a send.
2. Use a one-based 64-bit submission position and origin TID for identity.
   Cookies remain application data. Keep one correlation word in each
   event, interpreted by kind. Reject backward or exhausted positions.
   Check old 32-bit boundaries, partial submission and repeated cookies.
3. Make withdrawal independent of free submission space. A local request
   can become a cancellation entry. An accepted request spends its own
   reserved completion credit. Race reply, withdrawal and disconnect and
   account for every grant and credit.
4. Use one elapsed-time budget across retries. An idle synchronous caller
   may wait exclusively for one new reply. Reject preexisting work without
   consuming it. Leave unrelated service arrivals available to a dispatcher.
   Test the ordered and claimed paths and a busy service with a fake clock.

### Foreground control and service ownership

1. The terminal owns a bounded receive FIFO and one reader token.
   A control-only interrupt watch consumes one ETX. Ordinary reads stop
   at line boundaries. Preserve typeahead, report overruns and discard
   an incomplete line before executing another command. Exercise reader
   replacement, a denied reply, FIFO wrap and full-queue interrupts.
2. Init owns a child registry, one foreground binding and per-unit pending
   controls. Readiness must check the instance, acknowledge, publish and
   then commit. The launch policy owns device and storage authority.
   Test publication failure, pending deadlines, stale PIDs, shutdown and
   the active shell's exact job number. Stop the foreground child when
   the shell departs. Keep background applications independent.
3. The shell posts a run and a watch. Interrupt only the job bound to
   that run, using a separate management request. Drain outstanding
   tickets before returning to synchronous console I/O. If the terminal
   disappears, wait for a readiness event within the supervisor's existing
   deadline. Reinstall the watch on success. Otherwise stop the job so
   that recovery remains possible. Check ETX both with and after the command,
   subsequent input, process counts and natural completion on KVM.

### tmpfs publication

The single writer follows [ADR-0003](../adrs/0003-tmpfs-lifetime.md).
Keep the allocated extent in the launch contract. Only the adapter reads
the wire format, and only the store interprets persistent-within-boot
bytes. Model interrupted format, overwrite, append, deletion and slot
reuse. Check malformed and remapped images, all name and capacity limits,
real service restart and reboot. Preserve the direct-array VM benchmark's
original 144-page workload independently of the new layout.

### CRT and allocation boundaries

Entry owns startup sequencing and constructor order. TLS owns the immutable
module view and a per-thread mapping. Move that mapping to the stack before
clearing FS.base and releasing it. The callback lists detach a value and
release the node before calling application code. An explicit finalize can
recurse. Only the last process drain closes new registration when it observes
an empty list under the same lock. Exercise both a module finalizer and its
late TLS callback. Check a fork during a detached callback and workers
exiting from callbacks, including exact page recovery after warming.

The callback guard precedes the allocator guard through fork. Keep this
order while separating size selection, mapped slab ownership and C++ entry
points. Check alignment, overflow, VM rejection, refill and retirement at
every class boundary. Compare exported symbols before and after the split.
The concurrency phase measures alternatives to the allocator guard.

### Follow-through after stabilization

The [coordination work](concurrency.md) follows the module split.
The [C3 study](../benchmarks/coordination/ownership/README.md) tracks
the replacement of the global scheduling writer and its dependencies.

### Deferred C++26 library and diagnostics review

Keep this work separate from the scheduling comparison.

- [ ] Probe the installed headers and linked symbols under the actual
  kernel and user flags. Audit local algorithms, views, bit operations,
  numeric conversions and lifetime utilities for available freestanding
  equivalents. Compare semantics and generated code before deleting helpers.
  One concrete C3 probe is `std::bit_width` for a directory tier count.
  The hosted build passed. With the kernel's `-mgeneral-regs-only`, the
  installed libc++ `<bit>` pulled in `long double` declarations from
  `<limits>` that Clang rejected. Recheck toolchain support before moving
  this calculation off the integer builtin.
- [ ] Review [kernel diagnostics](../../kernel/log.hpp) and
  [user text output](../../include/xc/text.hpp). Evaluate compile-time
  format and type checking in the style of `fmt` and `std::format`.
  Separate formatting into bounded buffers from delivery. Preserve a
  minimal allocation-free panic path independent of services and locks.
- [ ] Test rejected formats, limits, truncation, early boot, panic and
  serial service recovery. Check stack use, image size, output cost and
  undefined symbols. Keep kernel floating-point registers reserved for
  user state and avoid implicit hosted runtime dependencies.

## Ownership and concurrent transitions

Follow [ADR-0005](../adrs/0005-smp-transitions.md) and
[ADR-0006](../adrs/0006-async-rings.md). Make each precondition visible
at the boundary where a caller can violate it.

1. Only the owner edits its local FIFO and deadline tree. A remote CPU
   publishes a complete assignment before waking a peer. Draining a stopped
   task ends its pin once. No code reads the departed slot after reclamation.
2. Take the VM lock before ordered task ownership when both are needed.
   Service pending invalidations while waiting. A failed attempt on a
   different root drops scheduling ownership and residency before waiting.
3. Local participation is bounded. Route, word and additional bank claims
   inside admission are try-only. No blocking, allocation or nested admission.
   A bank held before entry must be dropped before queuing for control.
4. Validate rights, capacity, reply credit and lifetimes before publishing a
   claimed batch. Fall back without observable effects. All paths use the
   same per-entry errors, ordering and accounting. Retire last references
   outside claims and scheduling ownership.
5. Each ring has one reader and one writer per direction. A deadline
   limits the wait. Explicit withdrawal decides request ownership. A
   delivered capability belongs to its recipient. A process exit, a reply
   and a cancellation compete for one terminal transition.
6. Init retains authority, service port identities and same-boot backing.
   A service owns each mapping and its reply tokens for one incarnation.
   The shell owns its input and foreground selection. Only init manages
   process identity and termination.

Use C++26 value types for distinct states and identifiers, scope-bound
guards for ownership, and `Result<T>` (`std::expected`) for operations with
a value or error. Encode native signed results only at the ABI boundary.
Keep control flow direct. New abstractions should remove duplicated rules
or enforce an ownership transition without adding a dispatch table.

## Verification

Select tests for the affected behavior. Use `XCORE_ACCEL=kvm xmake test`
with the relevant test names for guest development. Reuse verified results
when the image, driver and test inputs are byte-identical. Reserve the full
matrix for changes spanning the system. Use `xmake lint` and Clang address,
undefined behavior and leak checks on host models. Run ThreadSanitizer
separately for concurrent tests. Verify internal links and build from
fresh objects after path changes.

Compare release images at 2, 4 and 8 vCPUs on the same pinned KVM host.
Alternate control and candidate order. Include independent and shared
grant receivers, ordinary cross-CPU traffic, handle churn, scheduling,
wake latency and real service traffic. Record throughput, per-run p99,
resource return and separate lock profiles. Investigate repeated losses
with fresh boots. Save raw inputs, failures,
logs and checksums in `artifacts/benchmarks/stabilization/`.

| Check | Result |
| --- | --- |
| Entry | `445d719` passed 18/18 on both accelerators, host ownership and IPC sanitizers and 122 lint entries. The [implementation log](xcore.md#agent-handoff) identifies the protected samples. |
| K1 | Moved 25 kernel files. A recursive glob changed section placement. Explicit xmake source order restored byte identity for the production and lock kernels, boot archive, volume and standalone EFI. Rebuilt all three kernels, passed 18/18 KVM checks and verified 246 local links. |
| K2 headers | Removed the aggregate header. All 42 kernel headers compiled alone with the target flags. The 64-header kernel and xc graph had no cycle. KVM passed 18/18. The loadable bytes matched the control with llvm-objcopy. The ELF symbol string table differed. |
| K2 | Separated the process endpoint and device state. The target layout remains 5,376 bytes per process and 1,744 per thread. Compiled 43 kernel headers alone, with zero cycles across 65 project headers. Release KVM and TCG passed 18/18 each. IPC, ownership and local scheduling passed TSan, ASan, UBSan and leak checks. IPC passed six TSan runs and four more with the added endpoint reset assertion. |
| Host checks | After K2, xmake lint passed all 122 entries. The optional Python layout check passed on 75 headers and 251 links. A temporary fixture confirmed detection of a cycle and direct and transitive dependencies on private owners. |
| K3 CPU state | The private CPU array admits only owner access, remote posts, change signals and sampling. Shared the single-writer counter with VM. KVM passed 18/18, then the eight-CPU test passed again after removing a duplicate owner read. The layout check passed with 78 headers. |
| K3 context | Moved FPU, TLS, I/O and VM activation into the machine return module. Replaced the duplicated selection and flags with a 16-byte disposition pinned by the local current slot. Both KVM and TCG passed 18/18. The header check passed and the kernel has no undefined symbols. |
| K3 | Unified assignment publication for ordered placement, direct transfers and local expiry. The sender accounts for one arrival or reuses its own assignment, then publishes the complete slot. KVM passed 18/18 and a repeat eight-CPU boot. TCG SMP and the header check passed. |
| K4 timers | Moved time, deadline expiration and thread waits into dedicated units. Check the active count before comparing a sentinel deadline. The actual wait tag now participates in host tests for stale leaves, slot reuse, migration and overflow. KVM passed 18/18. Local scheduling, quiescence and shootdown passed TSan and ASan, UBSan and leak checks. The existing 5 ms source is unchanged. |
| K4 control | Extracted the post-call scheduler decision. Scope destruction drops the task guard before the VM guard. A call carries its pinned pre-exit owner through the final departure. KVM passed 18/18, including 12 joins, 12 racing stops and 144 replies per retire run. |
| K4 | One word operation now validates comparison, zero timeout, wait insertion and matching wakes under either a bucket claim or control. Only a held VM guard permits reuse of a resolved translation across retries. The KVM and TCG release suites passed 18/18 each, including aliases, remapping, COW, affinity, wake and timeout checks. |
| K5 wait decision | The no-work syscall, claimed IPC and ordered submission share the completion, block, backpressure and timeout rule. Reply and enter return Status internally. Added compile-time precedence checks and ran KVM 18/18. |
| K5 handoff | IPC handoff now owns the empty-ring check, one freeze of the submission prefix, bounded claims, transfer and ordered fallback. A completed transfer releases the route claims before selecting a root. KVM passed 18/18 and all 84 headers passed the layout check. |
| K5 | Trap dispatch no longer inspects placement. Rebuilt all three kernels. KVM and TCG each passed 18/18. TSan (eight IPC runs), ASan, UBSan and leak checks passed for IPC, ownership, CPU scheduling, quiescence and shootdown. Lint passed 143 files. Release text changed from 104,022 to 102,982 bytes with unchanged data and BSS. |
| K6 measurements | Verified 390 paired KVM boots, then 168 with two compilation alternatives. Counter and timing corruption of disposable inputs were both rejected by the host verifier. See the [comparison and controls](../benchmarks/stabilization/README.md). |
| K6 | Across 1,092 pinned KVM boots, retained 16 cached private checks. [Results and trade-offs](../benchmarks/stabilization/README.md#private-wait-probes) include rejected compilation and polling variants. Both kernel binaries, volume and archive reproduced the selected build. KVM and TCG passed 18/18 each. The five host models passed ASan, UBSan, leak and TSan checks with IPC repeated five times. The 4,511 files in artifacts/benchmarks/stabilization/k6.sha256 verified. |
| U1 | Serial and shell form the recovery console. A cold boot with no optional daemons retained three processes and zero memory regions. The same shell observed probe exit codes 1 and 2, started both services and completed the probe. Backing survived replacement with no handle growth. KVM and TCG passed 18/18 each. Both serial and supervision models passed TSan and ASan, UBSan and leak checks. |
| U2 programs | Grouped user programs by role, split host and QEMU tests and moved 51 datasets by domain. A CRT basename change affected the ELF symbol table. Keeping its original name restored byte identity of both boot images, the kernel, archive and manifest. KVM passed 18/18 after each build. |
| U2 | Boot and ELF formats now have separate public directories. A full rebuild reproduced both images, kernel, archive and manifest. KVM and TCG passed 18/18 each. All 84 headers compiled independently, all 291 links resolved and xmake lint passed 143 files. |
| U3 wire | Replaced the aggregate service header with explicit operation codes for each domain, scoped slots and badges, console I/O and lifecycle clients. The shell no longer includes tmpfs. KVM passed 18/18 and all 93 private and public headers compiled independently. |
| U3 | Launch and recovery share a checked public listener table. File and manager clients validate replies. Service contracts and KVM service and volume scenarios passed 3/3. The dependency and link check covered 96 headers and 293 links. |
| U4 grants | A reserved handle becomes visible at delivery. Ordered and claimed paths passed six fork, sibling and withdrawal cases, including exhausted generations. The IPC host model and four-CPU KVM standalone image passed 2/2. The child of a live anonymous listener could not inspect or map the queued grant. |
| U4 identity | Native clients use tickets from a noncopyable loop. The IPC model and eight-CPU KVM SMP scenario passed 2/2, including reordered equal cookies across 2³², 64-bit exhaustion, invalid producer distances and independent grants. Event and delivery sizes remain 232 and 256 bytes. |
| U4 cancellation | The host IPC model covered middle removal, sender retirement, an unread delivered grant, denied late replies, disconnect, reuse and 64 concurrent reply races. The focused four-CPU KVM request scenario passed with 16 reserved credits and another 16 local submissions. |
| U4 | Exclusive synchronous waits leave unrelated events in the inbox. Timed retries share an elapsed budget. The IPC model passed normal, TSan, ASan, UBSan and leak checks. Four-CPU KVM requests and two-CPU service recovery passed 2/2, including a busy ring, same-process call, zero deadline and earlier reply. |
| U5 terminal | The serial model passed wrap, denied acknowledgements, preserved typeahead and saturated interrupts. The four-CPU KVM requests scenario confirmed that ordinary applications cannot watch for console interrupts. |
| U6 | The supervisor now tracks opaque PIDs, shell-owned jobs and active control waits independently of service state. Service contracts and the KVM recovery scenario passed 2/2. The serial and service models passed TSan, ASan, UBSan and leak detection. Tests cover failed readiness publication, deadline wrap, stale commands and slot reuse. |
| U5 | Seven deterministic foreground event orders passed. The service model and KVM service replacement passed. Four-CPU KVM requests and two-CPU KVM volume passed, including two ETX timings, queued commands, background survival, shell replacement, faults and reboot. A debug probe traced the first extra page to a shell stack write at 0x102ff0 next to RSP 0x102fe0. The probe was removed. After first use all six resource counts match exactly. The result now carries only exit fields. All 102 headers compiled and 297 links resolved. |
| U7 | Separated tmpfs wire handling, namespace lookup and atomic record publication. The host contract and ASan, UBSan and leak checks passed, including remapping, interrupted mutations and all 64 slots. The two-CPU KVM volume showed an acknowledged write across a crash and append across a manual restart, then a clean reboot. Updated the expected tmpfs restart count to two. All 104 headers passed the dependency check. |
| U8 | Separated startup, TLS, registration, slabs and C++ operators. All 38 defined dynamic symbols remain unchanged. The four-CPU standalone KVM scenario passed, including a fork during finalization, 64 immediate exits per pass, recursive and filtered callbacks, late TLS, alignment, exhaustion and exact page recovery. All 105 headers compiled in isolation and 303 links resolved. |
| U9 | At 7cb7d8b all six KVM scenarios passed with identical images and driver across the two invocations. Reused the U8 EFI result and prior unaffected host contracts. Lint passed 148 entries. The [paired comparison](../benchmarks/stabilization/README.md#integrated-user-and-kernel-checkpoint) covers 104 boots. Verified 566 files under `u9.sha256`. Mixed services and four-CPU cross traffic need follow-up. |

## Agent handoff

Continue immediately with the [concurrency plan](concurrency.md#agent-handoff). Keep the two archived images together with their own drivers. The native ABI changed at U4.
