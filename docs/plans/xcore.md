# xCore implementation log for coding agents

This log records development checkpoints. For instructions and current results,
read the [first boot guide](../guide.md) and [verification guide](../verification.md).

## Objective

Agree on [observable acceptance criteria](../specs/xcore.md) for a modular microkernel OS, then build
and verify it with C++26, assembly, Clang/LLVM, xmake and headless QEMU.

## Release 0.2.0

The [GPT root and session gates](root-volume.md) now cover the protected
ext2 root, two successive local users, password and group persistence,
session loss and recovery through storage and manager replacement. The
[device gates](resources.md) cover isolated virtio-blk DMA and MSI-X.
Both launchers refresh the ESP on the same persistent disk. The FAT32
owner runs on a separate disposable volume in `system/storage`.
There is no fixed `/data` mapping. USB remains deferred.

[Open descriptions](../specs/descriptors.md) cover tmpfs, ext2 and
the FAT32 fixture. [Pthreads](../specs/threads.md) and C streams work in
the offline sysroot. The [optional LLVM build](../specs/libc.md#hosted-c26)
adds standard threads, containers, formatting, exceptions, RTTI and
floating-point conversion. See the [hosted audit](hosted-audit.md) and
[runtime foundations](foundations.md).

[N1 through N3](users-and-shell.md#native-coreutils-before-bash) deliver
23 native ELF commands. The command record and
grant paths passed host checks and KVM. The [command comparison](../benchmarks/system/coreutils.md)
records the costs. Both sysroots produced identical command binaries.
[The latest Bash probe](../benchmarks/bash-probe.md#root-volume-and-local-accounts)
resolved 17 of 26 controls and reached `signal.h`. No Bash executable has
linked. Continue with the missing general interfaces, directory lifetimes
and independent terminal sessions. Keep the recovery console available.

See [release verification](../verification.md#release-020) for the final
artifacts and checks. The full build exposed a missing handle table
dependency in the task growth check. The updated check also completed
its independent validation at a peak of 65,539 objects. A clean build
in a second directory exposed filesystem-dependent link order in the
disk owners and libc. Rebuild those targets when upgrading. Sorting
their inputs fixed the discrepancy. Disabling the xmake compilation
cache changes source names in unstripped symbols. Both kernel variants
had matching loadable bytes with the cache enabled and disabled.

### Native command integration at `2613213`

The ordinary release image passed all 19 `system/*` KVM scenarios
from two to 65 CPUs. The three unchanged volume, storage and identity
scenarios reused the same archive and guest inputs after a root fixture
correction. The remaining 16 passed with the updated driver. Both clean
root checks passed offline e2fsck. Independent header compilation,
25 script tests, ELF inspection of all 23 executables and `xmake lint`
on 220 translation units passed. The optional LLVM build previously
produced identical commands and boot images at `d3ab5f7` and passed
the different libc, root and FAT32 fixtures. See [command measurements](../benchmarks/system/coreutils.md)
for costs and archive digests.

## First release integration

The [system specification](../specs/xcore.md) defines the first delivery.
The [coordination work](concurrency.md) prioritizes ownership, asynchronous
progress and recovery. Keep a comparison
short when the actual call frequency or owner population rules out a
candidate. Compile-time policies can customize a reusable container when
callers actually differ. Keep locks, lifetime and resource policy at the
caller. Do not add a generic manager or a second implementation per user.

| Checkpoint | Completion criterion |
| --- | --- |
| CPU ownership | P0.6, C3, placement and [owner-scoped waits](../benchmarks/coordination/waits/README.md) complete. |
| C4–C6 | [Endpoint delivery](../benchmarks/coordination/endpoints/README.md), [retirement](../benchmarks/coordination/retirement/README.md), [interrupts and clocks](../benchmarks/coordination/time/README.md) complete. Carry the measured service regressions forward. |
| L1–L3 and R1–R3 | [Bootstrap, user-space ELF and independent management](construction.md) complete. The [launch study](../benchmarks/coordination/launch/README.md) records startup costs and the recovery protocol. |
| T3–T4 and C7 | [Native TCB and worker setup](../benchmarks/coordination/threads/README.md) and [concurrent allocation](../benchmarks/coordination/heap/README.md) complete. Verified cross-thread release and fork cleanup. |
| C8 | [Bounded tasks and file groups](../benchmarks/coordination/tasks/README.md) complete. Direct batches remain available. |
| C9 and library review | [Mixed failure tests and comparisons](../benchmarks/coordination/integration/README.md) and [freestanding checks](../benchmarks/coordination/integration/diagnostics.md) complete. Two-CPU grant delivery and shared receiver tails remain performance risks. |
| Release | 0.1.0 approved. Both images match the selected artifacts. See the [handoff](#agent-handoff) and [release procedure](../releases.md). |

The [libc roadmap](libc.md) concerns future source compatibility. The
initial delivery has a native C++ runtime and an evolving private ABI.

## Steps

- [x] Check the repository, project rules and available host tools.
- [x] Choose [the boot platform](../adrs/0001-boot-platform.md) and
      [service boundaries](../adrs/0002-user-services.md).
- [x] Finalize the program, thread, recovery and measurement contracts.
- [x] Boot a freestanding kernel through OVMF under TCG.
- [x] Bring up private address spaces, traps, timer preemption and at least
      two processors executing user code.
- [x] Deliver capability-authorized asynchronous IPC and user service supervision.
- [x] Start the serial driver, file system, shell and standalone programs.
- [x] Implement the [expanded runtime](../specs/runtime.md) including demand
      paging, COW, fork, user TLS and dynamic linking.
- [x] Move I/O and interrupt assignments to user space and authorize privileged calls with explicit handles.
- [x] Compile service definitions into the boot archive, implement supervision and test long-running services, one-shot jobs and periodic jobs.
- [x] Capture actual operation traces, compare indexing strategies and quantify their trade-offs.
- [x] Index memory, task, wait and IPC paths. Narrow lock scope, run independent kernel work in parallel and measure it.
- [x] Measure nested and contended locks in an instrumented build and collect a multithreaded baseline including tail latency.
- [x] Separate local scheduling, deadlines and cross-CPU wakeups from shared routing. Revisit VM revocation, page publication and allocation.
- [x] Compare candidates in KVM with 2, 4 and 8 CPUs, including rejection and reclamation checks.
- [x] Verify the agreed system and document how to reproduce the checks.

## Verification

Start the same image for manual and automatic serial sessions. Check observable
results at each layer.

- Inspect the EFI and ELF headers and fail on unresolved hosted dependencies.
- Check that the firmware transfers control, the kernel establishes its own
  mappings, and each CPU reaches a user context.
- Exercise timer preemption with more runnable work than processors. Use a
  guest workload that records progress on both processors.
- Check asynchronous delivery, authority denial, queue saturation, service loss
  and recovery. Run a normal request after each failure.
- Stress thread creation, affinity, synchronization, shared pages and
  reclamation on at least two CPUs. Measure IPC round trips, pipelined
  throughput and scheduling separately and include the emulator settings.
- Create a directory and file, read and change the contents, remove both,
  reject a boot-file mutation and verify that a fresh boot has no old RAM files.

### Results

| Check | Result |
| --- | --- |
| Initial repository inspection | The initial tree contains workflow documents and templates. There is no implementation or build configuration. |
| `pacman -Q`, `command -v` | Clang/LLVM/LLD 23.1.7, xmake 3.1.3, QEMU 11.2.0 for x86, OVMF and Python 3 are available. |
| `qemu-system-x86_64 -accel help`, `ls -l /dev/kvm` | TCG is available. The restricted development sandbox hides /dev/kvm. A later QMP check in the host environment confirmed that KVM is present and enabled. |
| QMP `query-cpus-fast` with `-machine q35 -accel tcg,thread=multi -cpu max -smp 2` and OVMF | The emulator exposes two distinct vCPU threads. Guest-side scheduling remains to be tested. |
| OVMF without a disk, `-bios /usr/share/edk2/x64/OVMF.4m.fd -display none -monitor none -serial stdio` | Firmware printed the expected missing boot device diagnostic on COM1. Stopped by the 9 s preflight timeout. |
| `xmake`, `llvm-readelf -l build/debug/kernel.elf` | Boot volume built with separate RX, R and RW kernel segments. |
| `xmake test contracts/boot` | Passed record, archive, ELF and adapter configuration checks. |
| `timeout 9s xmake run image` | OVMF booted the image and the high-half kernel logged XCBP acceptance with six usable ranges. The initial halt was stopped by the timeout. |
| Two- and four-vCPU TCG bring-up | ACPI enumeration and INIT/SIPI startup worked. Each CPU took a local timer interrupt, including after switching to a high-half-only page table. |
| `clang-format --dry-run --Werror` on C++ sources and headers | Passed with right-aligned pointer declarations. |
| `llvm-readobj --file-headers --sections build/debug/xcore.efi`, `xmake run efi`, `xmake run image` | Embedded resources and EFI subsystem present. Both images reached the XCBP entry and delivered two local timer interrupts on two CPUs. |
| xmake dependency audit | Repeated builds dropped from 3.094 s with redundant packing to 0.031 s with no rebuild. Touching the linker script relinked the kernel and both images. Changing only the embedded assembly rebuilt only the single-file image. `xmake clean` removed the archive and both images. `xmake build efi` worked without the separate-file image. |
| `xmake lint` | Initial host, adapter and kernel checks passed. A temporary naming violation was rejected by clang-tidy with a nonzero exit code. |
| Initial ring 3 check, two vCPUs | A static user ELF read system statistics, spawned a thread pinned to CPU 1, joined it with result 1 and requested a clean QEMU shutdown. Lint passed 18 translation unit entries. |
| Interactive q35 TCG session, two CPUs | `hello console` printed its PID. Created, appended, listed and removed a tmpfs file. Replacing the file, serial, echo and shell services raised their restart counts to 1 and preserved the file. A boot-file write returned read-only. |
| `fault io`, `fault page`, `fault nx`, `fault text`, `fault` | The supervisor reported exception vectors 13, 14, 14, 14 and 6. Subsequent commands continued. |
| Three `bg spin` processes, `ps`, `kill`, `stats` | Two CPUs preempted the three busy loops. Five system processes, 52,256 free pages and 10 capabilities remained, matching the pre-test counts in this build. |
| VM and loader refactor, dual-core TCG | The kernel and host boot checks passed. The default LLD segment layout booted all services. The static PIE self-test applied 11 base-relative relocations and passed authority, rings, sharing and reclamation checks. Two warmed runs ended at 52,355 free pages and 10 handles. A tmpfs restart preserved a new file. |
| Early clang-tidy check of the new allocator | Flagged a possible null pointer and the required spelling of the standard C++ aligned allocation type. Added an explicit null check and a narrowly scoped ABI naming exception. Also guarded the raw VM and dynamic table results. The subsequent lint pass covered 33 entries. |
| Repeated guest VM and fork checks | Sparse 1 TiB private and 128 GiB shared ranges, split protection and unmap, memory snapshots, kernel writes through COW, C++ heap, inherited TLS and handles, fresh rings, late wait, fault status and multithreaded fork passed. Three consecutive suite runs returned to 52,319 free pages, 10 handles and five live threads. |
| Native interpreter, two CPUs | Readelf showed only libchain.so in the PIE's dependencies and only libseed.so in libchain's dependencies. Three launches passed symbol, relocation, TLS, constructor and finalizer checks. Running welcome.txt returned an invalid-image error and hello ran next. Both host contracts and lint on 41 entries passed. |
| Two and four CPU TCG stress | Each CPU completed pinned handshakes, thread-local checks, cross-CPU migration, contended locks, IPC and COW. Thirty-two rounds gave 16,384 and 32,768 locked increments with 66 and 132 TLS destructors, including warm-up. |
| Host KVM, q35, two CPUs, 256 MiB | QMP reported enabled and present. Booted to the serial shell. The IPC, VM, fork, dynamic, SMP stress and benchmark programs passed. The tmpfs and echo services recovered, followed by a normal application and shutdown. |
| Initial automated TCG run | All five checks passed including the second boot and a dedicated loader fixture image. The final xmake wait lasted exactly 180 s although the guest had exited. Moved the outer watchdog to the host driver and kept independent serial deadlines. |
| Firmware packaging change | Switched the host-generated volume to FAT32. QEMU's virtual directory mode with forced FAT32 did not boot through OVMF. The standalone EFI file booted from a temporary one-file FAT32 volume generated by the same host packer. |
| Optimized and debug builds | All five host and QEMU checks passed with TCG and with KVM, including both boot paths. The style check passed for 44 translation unit entries. |
| Handle-based device access | Release suites passed on TCG and KVM. Verified UART replacement, denied claims and operations on wrong handle kinds, including after a user I/O fault. |
| Service manifest and host lifecycle | The simulated clock caught an early shell launch while a one-shot was still running. A successful exit now gates its dependents. Invalid records, stale PIDs, timeouts, rolling limits and shutdown order passed. |
| KVM service integration | Seven checks passed. The service fixture also passed six consecutive KVM runs. Reconfiguring the manifest left the kernel and init artifacts unchanged. Lint passed 47 entries. |
| Software fallback | One service test lost input after successive driver and shell restarts. Rearmed the UART with its source disabled, coalesced pending input and repeated the previously failing case successfully. |
| Pre-index release measurements, two KVM vCPUs | Three samples had median p50 of 11,684 TSC ticks, 219,648 single and 724,480 batched calls per guest second, and 1,963 ticks per dispatch. |
| Separate profiling kernel | KVM recorded 10,477 events on four vCPUs for tuning and 15,179 on eight vCPUs as a holdout. The recorder is compiled out of the normal target. |
| C++26 and standard results | All seven release checks passed under KVM. No undefined symbols in the kernel, init, static test programs or native interpreter. The linked example retains only its two native library dependencies. |
| Range benchmarks and fragmented VM | All eight KVM release checks passed. Compared 29 indexes on four and eight CPU recordings. The selected inline index and local edits reduced the guest median split and conflict pair from 42,507 to 5,503 ticks. |
| Ownership review | Nine KVM and host checks passed, including fault injection in the production VM and RAII cleanup after failed links. The range candidates and core rollback cases also passed ASan, UBSan and LeakSanitizer. |
| System-call entry and return | 13 measurements on two KVM CPUs, three runs each. Median self query fell from 1,398 to 204 ticks with 52 ticks of instrumentation. Two- and four-CPU register checks passed, including a four-CPU TCG fallback boot. |
| Index integration and IPC delivery | All eleven KVM and host tests passed, including queue saturation, 12 waiters, stale IDs, 256 scattered shared pages and 2/4 CPU workloads. Ownership, scheduler and page-index models passed ASan, UBSan and LeakSanitizer. |
| Parallel VM work | Twelve release checks passed, including the new eight-vCPU system test. Instrumented global locking peaked at one snapshot walk. Per-process locking reached 2/4/8. The nine-sample four-worker median fell from 21.71M to 16.61M TSC ticks with local invalidation. |
| Asynchronous reply and wait | KVM guest checks passed at 2, 4 and 8 CPUs, including permission revocation on another CPU. The host IPC model passed xmake, ASan, UBSan and LeakSanitizer with full credit and handle recovery. |
| Process and thread publication | All thirteen release checks passed. The eight-CPU KVM suite then passed ten consecutive runs with stable resource counts and cross-CPU revocation. |
| Syscall and root switch review | All thirteen checks and six more eight-CPU KVM suites passed. With the same host CPU set, direct root handoff lowered p50 from 8,200 to 7,406 ticks. A sibling handoff took 465 ticks and an empty poll 192. |
| Process exhaustion | KVM on 2, 4 and 8 CPUs passed four rounds with 26 available slots, one-at-a-time replacement, rejection of stale IDs and six restored resource counts. The ownership test now checks transfer after the source destructor runs. |
| Deferred idle wakeups | All 13 checks passed under KVM. Two independent streams completed 65,536 requests in a four-CPU median of 25.50M ticks against 45.16M. The two-CPU median was 1.7% slower. |
| IPC staging and publication | All 13 KVM and host checks passed. IPC and VM models passed ASan, UBSan and LeakSanitizer. Lint checked 84 entries after making the root handoff precondition explicit, checking the tree successor and removing benchmark copies. A four-CPU stream median fell from 25.50M to 16.31M ticks. Exclusive endpoint locks lost to shared batch validation. |
| Frame arenas | All 13 KVM and host checks, another eight-CPU suite and the sanitized rollback test passed. Eight band sizes and an interleaved repeat covered 297 synchronized workloads. On eight CPUs the 64-page median fell from 30.44M to 13.60M ticks and the repeat fell from 31.12M to 13.65M. |
| Deferred region destruction | The full KVM suite and the sanitized IPC model passed. The host allocator now requires an available scheduler lock at both allocation and free. Cancelling 16 distinct resident grants on either endpoint returns all data and slab pages. ThreadSanitizer also passed the concurrent frame and rollback tests. |
| Thread and wait calls | All 13 KVM and host checks passed. Three two-CPU medians fell from 238 to 190 ticks for setting the current TLS base, 232 to 190 for querying affinity and 254 to 220 for an empty private wake. Invalid, protected and unmapped words still fail. |
| Read-only execution state | All 13 checks and repeat four- and eight-CPU KVM suites passed. The 2-CPU guest measured 62–64 ticks for mapped reads alongside 188–190 for calls and 52 for instrumentation. Migration, child identity, write faults, denied edits and kernel stores were exercised. |
| Asynchronous UART | All 14 release tests passed with KVM and TCG. The serial model passed ASan, UBSan and LeakSanitizer with blocked writes, FIFO limits, exhaustion, clock wrap and cancellation. A guest transferred all 11,357 license bytes, normalized for serial newlines, before responding to the next queued command. |
| Service reply loop | All 14 KVM and host checks and lint passed. Repeating the service suite twice and the eight-CPU suite once passed. An early build let a self-restart notice precede the acknowledgement. The supervisor now acknowledges it immediately. The test repeats shell restarts three times. Sanitized host coverage includes a full SQ and CQ together and deadline accounting after revoked tokens. |
| Page-table control | All 14 checks passed. A new guest test covers 512 contiguous leaves, 512 scattered leaves and 32 snapshots. Warming the first sparse test before measuring prevents an executable page fault from skewing exact reclamation counts. The scaling driver captured nine control samples per topology. |
| Page-table reclamation | All 14 checks passed with KVM, followed by a second eight-CPU run. Host ownership passed ASan, UBSan, LeakSanitizer and TSan. The [six builds](../benchmarks/README.md#page-table-reclamation) cover 162 guest samples. The selected checked build reduced two-CPU dense drop from 967,064 to 301,172 ticks. Tests exercise all 512 slots, protected leaves, allocation failure at each level and offset sparse snapshots. |
| Concurrent tracing | The index test now reads snapshots during eight concurrent appends. It passed with TSan. Separate KVM profile boots produced 7,642 records on four CPUs and 10,822 on eight CPUs. |
| SMP control | All 14 KVM and host tests passed including the new workload. The production kernel contains no lock report. Nine uninstrumented runs per CPU count and separate lock profiles show 72,549 queued VM lock acquisitions on eight CPUs and 93,618 acquisitions of the scheduler lock under a VM lock. |
| VM-independent calls and sender storage | Fourteen tests passed including same-core handoff pairs, rebalancing, 20 remap lengths, concurrent COW stores and remote write denial. The [mailbox sweep](../benchmarks/ipc/mailbox.csv) compares 216 measurements. Eight-CPU IPC batch p99 rose from 177,142 to 1,125,220 ticks after just dropping the VM lock. Retaining the active root and allowing eight batches per endpoint brought this to 98,266 and 92,294 on repeat. The host test fills the inbox, cancels a middle sender and verifies FIFO delivery. |
| CPU ownership | All 15 tests passed on both KVM and TCG and five further eight-CPU KVM runs passed. The host queue model passed ASan, UBSan, LeakSanitizer and TSan. Guest checks include idle redistribution, repeated migrations and rearming a timer after a remote wake. [Handoffs](../benchmarks/README.md#cpu-ownership) on eight CPUs went from 12,371,280 to 1,657,478 ticks with balancing. IPC notification publication, I/O lease activation and startup now account for immediate remote dispatch. |
| Batched translation retirement | All 16 tests passed with both KVM and TCG. Host ownership and packed TLB command tests passed ASan, UBSan, LeakSanitizer and TSan. The [invalidation sweep](../benchmarks/README.md#translation-invalidation) compares 9 builds and repeats across 2/4/8 CPUs. At eight CPUs single-page write revocation p99 fell from 32,938 to 7,450 ticks and measured 8,458 on repeat. The ownership test detaches 64 pages and six ancestors under allocation failure and retains the last shared wait identity through cancellation. |
| Runtime fork boundary | KVM passed all 16 tests. Each regular forktest forks 16 times while a sibling allocates and registers callbacks, verifies that the child allocates and exits through the CRT, and observes the inherited TLS destructor via a shared mapping. The 2/4/8 CPU transcripts include the new success marker. |
| Independent IPC and mapping workloads | All 16 KVM tests and TCG system/volume, efi and smp passed. The private endpoint pool remained independent under exhaustion. A worker dropped 15 unread calls and handed off one token. Eight CPU control runs recorded 12,827 queued scheduler acquisitions out of 13,505 for channels, and 34,393 queued pool acquisitions out of 37,842 for aliases. The regular timing images do not include lock probes. |
| Frame alternatives and CPU-owned pools | All 17 KVM tests passed. The concurrent pool test passed TSan, ASan, UBSan and LeakSanitizer. IPC lifecycle tests also passed ASan, UBSan and LeakSanitizer. [Host and KVM trials](../benchmarks/README.md#frame-ownership-and-typed-pools) include 810 guest samples. Keep the physical frame map. Sharding the typed pools reduced queued pool locks from 34,393 to 126 in three eight-CPU aliases rounds. |
| Mapping authority | All 17 KVM tests passed. A TSan-checked test paused a mapper, closed and reused its capability slot and confirmed that the in-flight mapping kept its own reference. In three eight-CPU aliases rounds, scheduler acquisitions fell from 19,953 to 1,546. None of the 19,507 handle table acquisitions queued. |
| Shared page publication | 17 KVM tests passed. TSan, ASan, UBSan and LeakSanitizer passed the host test with eight workers on nine object shapes. [Aliases](../benchmarks/README.md#shared-mappings) covers 405 KVM observations. Eight-CPU elapsed median fell from 10,347,736 to 5,277,278 guest ticks, with radix resident p99 down from 4,570 to 1,446. |
| Parallel snapshot coordination | A two-vCPU KVM run completed all work but recorded no overlapping walks. A host simulation reproduced the early release. Two-stage rendezvous retained the peak assertion and recorded first-run peaks of 2, 4 and 8 in the next concurrent suite. |
| Guest isolation and channel stress | A second 2-CPU miss under 18 concurrent guest CPUs on 12 host threads reproduced the load sensitivity. Three full KVM suites passed with per-build guest reservation, including both passes through the channel close, migration and timeout checks. No overlap assertion was relaxed. |
| Local IPC | Three complete KVM runs passed all 18 tests. The 8-slot host quiescence test passed TSan. The [admission sweep](../benchmarks/README.md#local-ipc-admission) covers 189 observations. In a separate eight-CPU profile, scheduling acquisitions fell from 13,478 to 1,202, queued from 12,913 to 531. |
| Cross-CPU handoff | KVM 18/18 and the 1,536-round parking test under TSan passed. Scaling and lock reporting accepted a 4-CPU map. A duplicate map was rejected. [702 pinned trials](../benchmarks/README.md#cross-cpu-posting-and-parking) include different layouts, fixed poll budgets and reboots. Enabling colocation restored the two-CPU stream median from 46.8M to 16.2M ticks. |
| Claimed IPC | All 18 KVM checks and the three 2/4/8-CPU TCG system tests passed. A concurrent host model checked 8,192 calls and replies per run under TSan and ASan, UBSan and leak checks. The [shared service study](../benchmarks/README.md#shared-service-contention) includes 567 measurements and counts the remaining failed claims. |
| Local deadlines | All 18 KVM checks passed. The [timer experiment](../benchmarks/README.md#local-deadlines) records 270 samples, six lock profiles per CPU count and unchanged tick-limited tail latency. |
| Ticket rollover | Both counter variants passed host ThreadSanitizer and the full KVM suite. [972 observations](../benchmarks/README.md#ticket-counter-wrap) compare two orders and three CPU counts. |
| Relay and exit regressions | All 18 KVM checks and dual-core TCG volume passed. Retire checks 12 joins, 12 racing stops and 144 replies. Each relay completes 256 real waits and wakes per CPU. |
| Distributed word waits | All 18 KVM checks, 2/4/8-CPU TCG system runs, three additional KVM volume and SMP pairs and host scheduler ThreadSanitizer passed. [Guest results](../benchmarks/README.md#address-waits) distinguish wake attempts from 2,048 guaranteed eight-CPU waits. Rechecked COW, access removal, 65-page unmap and cross-process remap. |
| Logical xAPIC destinations | All 18 KVM checks and three TCG system boots passed. The [target sweep](../benchmarks/README.md#interrupt-destinations) covers 792 samples and every guest CPU count from 2 to 8. The sparse workload exposed region serialization on distinct keys. |
| Translation edits | Full KVM suite, expanded allocation rollback and Clang address, undefined behavior and leak checks passed. Across 27 optimized guest runs the [unchanged operations](../benchmarks/README.md#unchanged-translations) triggered no remote invalidations or drains. |
| Published sparse pages | Passed 18 KVM checks, concurrent host publication under TSan, ASan, UBSan and leak checks. Compared 693 guest trial samples, host memory use, 2/4/8 guest lock reports and four extra paired two-CPU boots. See [sparse pages](../benchmarks/README.md#sparse-shared-pages). |
| Batch retirement | 405 KVM trials per workload plus lock runs at 2/4/8 vCPUs, all 18 KVM checks and TCG SMP passed. ASan found an early teardown of the new host test's result array. Reordered the objects and passed ASan, UBSan, leak detection and TSan. Fixed long serial lines exposed by TCG and checked the last field on both accelerators. See [return trials](../benchmarks/README.md#returning-physical-frames). |
| Control paths | Full KVM suite and TCG SMP passed. The driver confirmed a peer had I/O access before dropping the lease. The peer faulted on the next read with vector 13 and the replacement reached running state on KVM 2, 4, 8 and TCG 8. |
| Capability baseline recovery | Preserved the original patch, comparison runs, transcripts, binaries and raw samples under `artifacts/benchmarks/capbase-7b8ea7c/` before rebuilding. Verified all 66 entries in `SHA256SUMS`. The 108 timed observations match the 12 serial transcripts and all six resource counts returned to their warmed values. |
| Capability workloads | Both KVM and TCG passed all 18 release checks on the recovered patch. The volume, standalone EFI and SMP transcripts include the two new workloads. The first lint run also identified four possible null accesses in the existing scheduler. |
| Local handoff invariants | Made the mandatory FIFO dequeue explicit and cleared the saved thread on departure. Repeated both full release suites (18/18 each). `xmake lint` passed all 122 entries. |
| Memory capability trials | Compared per-CPU deltas, arena counters, reference transfer, bank waiting policies, register results, 2/4/8 banks and full hints. Native IPC and ownership tests passed TSan, ASan, UBSan and LeakSanitizer on the host. The IPC test also passed after extra register and cross-bank checks. |
| Bank selection and ABI | KVM and TCG passed 18/18 in release. Checked 354 pinned timing and lock boots against serial logs. Replayed a 48-slot trace and a new 13,064-record eight-CPU trace. `xmake lint` passed 122 entries. [Results](../benchmarks/README.md#handle-ownership) include the higher grant p99. |
| Host mapping handshake | A repeat TSan check caught the global libstdc++ barrier allocating its tree on first use. Replaced the one-shot handshake with two latches. The IPC test passed ten TSan runs without suppressions, ASan, UBSan, leak checks, xmake and a further clang-tidy check on the edited test. |
| Claimed memory grants | Checked generation reuse, mixed and denied grants, each credit split, contention, exit and full tables. Corrected a test that expected the raw sequence instead of its encoded cookie. IPC passed TSan ten times and ownership once. Both passed ASan, UBSan and leak checks. The freestanding register policy rejects the installed standard library's floating-point limits via `<span>`. Keep the frozen pointer and bounded count together on the submission path. |
| Grant selection | The [comparison](../benchmarks/README.md#grant-transfer) adds 666 pinned KVM timing and lock boots to the preceding 354. Matched the selected kernel byte for byte with the release test build. Both accelerators passed all 18 checks including shared receivers. The final kernel has no unresolved symbols. |
| Transfer checkpoint | `xmake lint` passed 122 entries. Verified 4,587 files in `transfer-checkpoint.sha256` including build inputs, candidate images, raw samples, test outputs and the standalone EFI application. |
| Stabilization | The [kernel and user checkpoints](stabilization.md#verification) separate task, service, request, file and runtime ownership. The [pinned comparison](../benchmarks/stabilization/README.md#integrated-user-and-kernel-checkpoint) records gains and losses. |

## Agent handoff

Continue after 0.1.0 with [runtime foundations](foundations.md) and the
[six native runtime stages](libc.md). Retain the evidence below.

The [coordination review](concurrency.md#agent-handoff) closes C9.
The [construction record](construction.md) covers root authority,
transactional launch and manager recovery. See the
[service guide](../specs/services.md#replacing-the-manager) for the
failure contract. Keep all older image and driver pairs identified
by the [baseline ledger](../benchmarks/baselines.md#local-storage).
The archived captures retain their original paths.

### 0.1.0 acceptance

- The release build under xmake matched the selected C9 kernel, archive
  and firmware volume. Its standalone EFI application matched the
  checked build as well. SHA-256 prefixes are `9a0fc73cfce9`,
  `5095ba2edb75`, `8d3541980df7` and `4d01636f1672`, respectively.
- `XCORE_ACCEL=kvm xmake test -j1` passed all 35 tests. The 14 guest
  scenarios include the diagnostic overlap guest, 65 CPUs, 5 GiB of
  RAM, two firmware packages, loader failure, adoption, mixed clients
  and a fresh boot. A separate KVM session through `xmake run image`
  followed 19 README and guide commands and powered off normally.
- `xmake lint` passed with 186 clang-tidy inputs. All 150 standalone
  headers and 25 Python tests passed. The [coordination checkpoints](concurrency.md#verification-for-coding-agents)
  identify the sanitizer builds and affected tests. Development and
  release guest checks in this phase used KVM exclusively.
- The cold archive check verified 393 image and driver pairs across
  419 registered stages. All 40,302 history rows matched the tracked
  sources byte for byte. The compressed measurements, checks and
  candidate patches live under
  `artifacts/benchmarks/checkpoints/20270101T130602Z/`. The two
  boot artifacts and checksums live under `artifacts/releases/0.1.0/`.
  No experiment depends on volatile temporary storage.

The [remaining costs](../benchmarks/coordination/integration/README.md#rechecks-and-remaining-costs)
include two-CPU grant transfer and shared receiver throughput and tails.
Keep the recorded controls. Bring a new, testable explanation before
changing the IPC protocol. The next release must supersede any changed
[decision](../adrs/README.md#release-boundary) with a new ADR.
