# Changelog

## Unreleased

### Added

- [Bounded diagnostics](docs/specs/runtime.md#bounded-diagnostics) check literal fields and types at compile time. Kernel faults and shell status output use the same conversion code. Release user images omit static symbol tables.

- `fg` reattaches to the same JobId after a prolonged manager outage. The prompt stays available for recovery commands.

- [Scoped C++26 coroutines](docs/specs/runtime.md#asynchronous-scopes) support structured joins, cancellation, deadlines and bounded frame storage. Foreground jobs keep accepting interrupts during manager recovery. The probe checks the filesystem and Echo concurrently.

- [Concurrent allocation](docs/benchmarks/coordination/heap/README.md) separates small-object owners by size class. `heapbench` checks local turnover, cross-thread returns, migration and page pressure.

- A [replaceable service manager](docs/specs/services.md#replacing-the-manager) recovers live instances, timers, operator intent and foreground jobs. Try `crash manager`. The root holds stable capabilities and recovery records. Other interrupted controls report an unknown outcome for inspection.

- XCBP v3 selects a static root. A [user-space ELF builder](include/xc/elf/prepare.hpp) now creates ordinary programs through one [process construction transaction](docs/specs/runtime.md#constructing-a-process). A private draft supports demand-zero storage, initialized ranges, attenuated shared mappings, snapshots, writes and seals.

- Worker threads reserve aligned private storage together with the guarded stack. Join also releases the storage after raw thread exit.

- [Native thread state](docs/benchmarks/coordination/threads/README.md) provides direct user-space reads of the thread pointer and IPC ring addresses.

- A [monotonic clock](docs/specs/runtime.md#reading-execution-state) supports absolute nanosecond deadlines for sleep, address waits and IPC. Each CPU programs its next alarm independently of the scheduling quantum.

- [IRQ delivery](docs/adrs/0009-device-authority.md) can defer a busy driver after acknowledging the hardware. An unrelated interrupted task can keep its address space active.

- A [sparse unmap workload](docs/benchmarks/coordination/retirement/README.md) verifies repeated address reuse across CPUs. Sparse ranges can now retire in one asynchronous batch without evicting resident CPUs.

- [Address wait experiments](docs/benchmarks/coordination/waits/README.md) compare queue indexes on the host and measure wake batches and independent address spaces under KVM.

- The population check holds 137 child processes and 274 client threads. The KVM [comparison driver](scripts/compare.py) can repeat the same measurements after growing both task directories.

- A [kernel review](docs/kernel-review.md) documents CPU ownership, global writer contention and remaining IPC trade-offs.

- `supervisor-bench` measures child tracking and service scheduling at several populations. The [results](docs/benchmarks/coordination/capacity/services.md) include early height termination, dependency fan-out and list costs.

- A launch can set separate budgets for threads, direct children, handles and queued messages. Applications can lower their own [task limits](docs/specs/runtime.md#resource-policy) and inspect the inherited policy.

- The [capacity review](docs/benchmarks/coordination/capacity/README.md) includes a post-growth host benchmark and two KVM wake targeting studies.

- The [vacancy benchmark](docs/benchmarks/coordination/capacity/README.md) compares hierarchical and container bitmaps with linked groups under sparse and dense churn.

- Six IPC traces vary batch widths, CPU placement and destination sharing. The [acceptance study](docs/benchmarks/coordination/acceptance.md) includes client progress, fairness and per-lane tails.
- `lifegroup` times concurrent creation and retirement in one process per CPU. `dispatch transfer` checks TLS and placement on every leg of a timed migration.
- Lock diagnostics distinguish process, control queue, device and directory contention. Analysis tools still read the previous global admission reports.
- `sysbench base` checks actual FS changes against unchanged pointers. `sysbench threadlife` and `sysbench thread_remote` measure creation, first user entry and join. `tls` isolates user access to the thread pointer and rings.
- A [KVM baseline ledger](docs/benchmarks/baselines.md) compares each workload, topology and metric with both the prior stage and earlier best measurements.
- The KVM scaling driver measures independent IPC beside thread creation and retirement. Lock profiles distinguish scheduler ticket wait from time spent closing admission.

- Ctrl+C stops the active foreground application. The shell preserves queued commands and waits for a readiness event when the serial driver is replaced.

- The serial driver accepts a control-only interrupt watch. It keeps ordinary input buffered and reports overflow without executing a truncated command.

- A request can be withdrawn before or after submission. Each cancellation reuses the original ticket and completion credit, including under full ring pressure.

- Agent instructions, a release workflow, and reusable templates for specifications, work plans, and architecture decisions.
- Initial xCore system specification, implementation plan and decisions on UEFI boot and asynchronous user services.
- Acceptance criteria for SMP, native C++ programs, service recovery, volatile tmpfs and performance measurements.
- xmake builds a bootable FAT32 image with a configurable UEFI adapter, a versioned xCore Boot Protocol, a high-half ELF64 kernel and host contract tests.
- ACPI processor discovery, AP startup, per-CPU descriptor tables and timers, physical frame allocation and isolated page tables.
- A standalone xCore EFI application embeds the native kernel and boot archive and uses the same boot protocol as the FAT32 image.
- Independent, incremental image targets and an `xmake lint` task for clang-format and clang-tidy.
- Native static ELF programs, user threads, CPU affinity, address-based waits, shared pages, per-thread IPC rings and a freestanding C++ runtime.
- A user-mode serial shell with native applications, process control, crash diagnostics and a supervised tmpfs that retains files across service restarts within a boot.
- Address-space intervals, sparse anonymous and shared memory, partial unmapping, protection changes, copy-on-write snapshots and native fork and wait.
- ELF program-header loading, per-thread FS.base, a freestanding C++ allocator and a port plan for a future libc.
- A user-mode ELF interpreter resolves transitive shared libraries, relocations, TLS and startup and termination callbacks from the boot archive.
- Apache License 2.0 and attribution to Z2N Open Source in the repository and both boot images.
- The launcher selects KVM when available and can explicitly use multi-threaded TCG.
- Guest checks for timer preemption, pinned parallel user threads, migration, thread-local destructors and IPC and scheduling performance.
- Headless QEMU tests for both boot paths, clean reboot, service replacement and link failures.
- Explicit system, I/O range and interrupt capabilities, separate endpoint rights and user-selected hardware assignments. Device leases end when their handles close or the driver exits.
- A compiled service manifest, dependency readiness, manual lifecycle controls, graceful stop deadlines, retry limits, one-shot jobs and non-overlapping periodic jobs. Use `svc` in the shell.
- C++26 for all targets, non-throwing `std::expected` results for guest C++ and kernel operations, and ownership diagnostics for handles, mappings and threads.
- KVM trace collection, 29 range-index candidates, a packed interval index with allocation-free tree promotion and a guest fragmentation test.
- Scope-bound acquisition and rollback for image loading, kernel reservations, shared regions, heap and TLS storage, service handles and test processes. Native VM tests exercise partial allocations and independent unmapping under pressure.
- Direct returns for register-only queries, checked SYSRETQ, FPU saves on handoff, batched translation revocation, a syscall microbenchmark and processor-state tests.
- Indexed scheduling and deadlines, direct task lookup, wait queues by address and event source, and hierarchical free-slot maps. Shared memory adapts its page index to object size.
- Direct IPC delivery to waiting receivers, indexed outstanding calls, and guest checks for wait cancellation, shared aliases and simultaneous snapshot workloads.
- Per-process VM locking, CPU residency masks, local single-page invalidation and shorter syscall paths. A two-to-eight CPU guest benchmark checks kernel overlap, isolation and resource recovery.
- Asynchronous replies on the same submission ring as requests, batched reply and wait in echo and tmpfs, a host IPC model and a multi-CPU test for permission revocation and COW.
- The scheduler releases its lock during private ELF loading, stack construction, fork copying and address-space teardown. An unpublished process owns rollback until publication.
- Empty ring polls check published indices and an inbox hint. Sibling handoffs retain their translations and uncontended process switches can go directly to the next root.
- A process stress test covers parallel fork, orphaned children, exit while a sibling creates threads, slot exhaustion, generation reuse and resource recovery.
- Idle CPUs receive work notifications after local selection, outside the scheduler lock. Two independent service streams measure the effect on IPC.
- Submission rings stage work per CPU before entering the scheduler. Uniform requests share a permission check and completion batches publish one cursor update. Tests exercise every receiver credit count across a ring wrap.
- Frame allocation now uses eight independently locked hierarchical bitmaps. The host suite checks sparse memory, contention, remote frees and full recovery.
- Handle installation and final shared-page reclamation now leave the scheduler available while allocating slabs or destroying regions, including pending grants on disconnect.
- Local affinity queries and thread pointer changes avoid the scheduler. Waking an uncontended private word validates its mapping without instantiating a page.
- The native C++ runtime reads the clock, thread ID, CPU and affinity from kernel-published read-only mappings. Native entry points remain available during startup.
- The serial service sends bounded bursts on transmit interrupts, queues up to 16 writes and preserves input for replacement readers. A pipeline test compares a full file with the archive while the next command is already queued.
- The supervisor, echo, tmpfs and terminal share batched reply handling with bounded backpressure. Restart and readiness acknowledgements precede notifications and publication. Condition waits restore their lock on scope exit.
- The guest compares dense and sparse page-table reclamation with equal-sized mapping sets and a separate COW loop. All guest benchmarks share the same fenced timing primitive.
- Page tables track occupied entries, reuse COW destination paths and invalidate individual pages when a local table survives. Protected slots survive partial unmaps.
- Use `xmake run locks` to count contention in a separate kernel. The `contend` command reports throughput inputs and latency percentiles for concurrent clients, yields and word handoffs.
- Register-only task operations and IPC can keep the active root without taking the address-space lock. Senders own queued storage and endpoints admit up to 128 waiting requests. The shell includes dispatch, migration and shootdown workloads.
- Each CPU owns its ready FIFO and timers. Siblings rotate without a shared lock. Cross-CPU notifications coalesce, and idle CPUs receive eligible work from busy peers.
- Targeted TLB invalidation overlaps interval edits with remote work, holds frames until acknowledgment and batches permission changes. The KVM range sweep measures both the writer and all readers.
- Applications can create private reply channels and pass send-only handles to children. KVM tests measure colocated and cross-CPU RPC, concurrent shared pages and per-workload lock contention.
- CPU-owned slab lists support remote returns and low-memory borrowing. The allocator benchmark compares two atomic bitmaps and two hot-word caches against the striped frame map.
- Capability metadata and mapping requests read only their process's handle table. Mapping retains the referenced region before releasing the lock.
- VM-owned area pools and acquire/release publication of resident shared pages remove pool and region locks from common mapping and fault paths.
- The `channels stress` regression covers timed waits, migration, endpoint reuse, late messages and grant reclamation. QEMU drivers now reserve one guest slot per build directory.
- Independent clients can transfer an assignment directly to a waiting local peer. A per-CPU admission flag protects the transfer against stop, affinity changes and slot reuse.
- Cross-CPU IPC posts runnable slots to their owners, with bounded polling after releasing every claim. `XCORE_VCPU_MAP` fixes the KVM thread layout for repeatable comparisons.
- Plain asynchronous flushes and mailbox drains can claim just the communicating processes. Shell statistics distinguish queued messages, ordered batches, local and remote wakes, and idle polls.
- CPU-local sleep and IPC timeout handling with atomically published timer ownership, stop-time assignment accounting and guest deadline measurements.
- Cross-process waits through distinct aliases and a regression for remote replies, stale deadlines and thread teardown during process stop.
- Independent wait queues for address-based synchronization, local translation hints with revocation checks, and brief same-root polling. The scheduler accounts for transfers in per-CPU rows.
- Targeted xAPIC multicast for wakeups and translation invalidations. Guest benchmarks vary the active CPU subset and fault distinct keys in sparse shared memory.
- COW and permission changes invalidate only changed translations. Empty reservations can be removed without evicting remote readers. Statistics separate root drains from ordinary shootdowns.
- Sparse shared objects distribute inserts across independent partitions. A remap can find any published frame without entering the writer queue.
- Batched physical returns group retired private and shared frames by arena. The `parallel reclaim` workload checks local, interleaved and last-mapping returns.
- Device lease changes and launch argument copies release scheduler ownership before waiting for other CPUs. `crash serial revoke` tests I/O revocation across CPUs and service recovery.
- The `parallel handles` and `channels grants` workloads check handle reuse, rights and cross-CPU transfers in the system suite and report latency and throughput in the benchmark drivers.
- `parallel siblings` measures handle allocation and release by threads sharing one process.
- `channels fanin` and `channels fanin grants` exercise a service shared by all other CPUs. The new `ipc_grants` statistic counts handles transferred by local IPC batches.
- Release capture, paired KVM launches and independent CSV verification for archived builds. Lock profiles also cover retirement, service traffic and pinned dispatch.

### Changed

- Directory reads return several entries per request and the shell groups the output. File edits keep one publication point.

- Each endpoint now uses one list for outstanding and queued requests. Uniform batches can fill several waiting receivers without a process-wide write transaction. The kernel stores 384 fewer bytes of credit metadata per thread.

- Waiters on a private virtual address or shared memory offset now have
  a FIFO in their own address space or backing object. This removes
  the machine-wide wait chains and the 1,040-byte cancellation index
  from every process. The first wait in an owner allocates a page
  retained until teardown. The [comparison](docs/benchmarks/coordination/waits/README.md)
  covers collision bounds, memory and remaining handoff costs.

- [CPU placement](docs/benchmarks/coordination/placement/README.md#choosing-among-many-cpus) recognizes a single CPU in any affinity word and checks load once per candidate. Concurrent mask changes now have a KVM regression test.

- A thread can move itself between CPUs without taking the process writer. [Placement measurements](docs/benchmarks/coordination/placement/README.md) separate handoff, polling and cache-line costs.
- A newly runnable local peer gets a FIFO turn on syscall return. Local rotation and a blocking handoff share a direct address-space switch. Dense directory pages hold 63 stable process gates in the ordinary kernel, reducing memory retained after a high population.
- A queued process writer now stops late claim attempts before they can delay its progress. An invalid lifetime measurement reports which CPU missed the overlap window and whether it started late.

- The host suite now tests the production gate protocol directly. The fixed 32-slot admission models remain reproducible at `95a91b3`.
- Each process now controls its own lifecycle, endpoint and local readers. The last assigned CPU reclaims the address space. Cross-CPU control posts and supervisor delivery no longer require a system-wide scheduler ticket. See [the protocol](docs/adrs/0005-smp-transitions.md#coordination).

- Shared address wakes recheck the queue after switching owners. A busy bucket can accept multiple queued callers without a system-wide writer.

- Concurrent task allocators can reserve and return independent slots without queueing behind directory growth. A [host comparison](docs/benchmarks/coordination/ownership/README.md) records throughput and fairness.

- Device and port lifetimes use per-object references. Interrupt delivery checks the current lease before publishing an event.

- Each CPU protects its own list of pending stop and affinity changes. Different producers can post control requests concurrently.

- System statistics sample CPU-local counts without stopping unrelated processes. [Reading execution state](docs/specs/runtime.md#reading-execution-state) describes the guarantees for concurrent samples.

- Task allocation reuses free slots in the first directory segment before visiting extended storage. The [growth checks](docs/benchmarks/coordination/capacity/README.md#keeping-small-jobs-local-after-a-peak) include fixed-layout controls and independent wake traffic.

- Kernel range and page indexes no longer include superseded AVL, stepped-search or split-leaf experiments. The packed range index and concurrent sparse page implementation retain their existing behavior.

- The [benchmark ledger](docs/benchmarks/baselines.md#local-storage) verifies archived images without expanded experiment trees. Intermediate per-lane exports were retired after replay against retained timings.

- System tests check progress between successive rounds and validate complete output fields. Both host measurement drivers share the workload checks. The volume smoke test collects one sample, and the IPC and syscall reports share the percentile implementation.

- Ordinary kernels no longer scan other CPUs or count overlapping snapshot walks for `stats`. Pinned workers check user progress. `xmake test locks/overlap` checks snapshot concurrency with the diagnostic kernel on KVM.

- Historical ready queues and fixed-size frame allocator models now live under `bench/`. VM ownership checks exercise the active sparse allocator, including single-owner and mixed batch returns.

- VM areas carry byte-sized permission sets, raising density from 33 to 36 areas per slab. The kernel checks the full protection argument before conversion. Supervisor startup avoids redundant initialization of its edge and deadline arrays.

- Logical CPU IDs occupy 16 bits. The scheduler accepts runtime-sized affinity sets. User code can bind to any online CPU, read each word and inherit the full set across creation and fork. KVM checks exercise 9 and 65 CPUs.

- The xAPIC backend discovers enabled physical IDs, validates ISA routes and sizes boot storage per machine. Active page tables support multiple CPU words. Frame references and profiling keys preserve high bits.

- `cpu_count()` reads the boot-time topology on the clock page. `cpu_statistics(i)` samples one processor through registers without requesting an aggregate scheduler snapshot.

- The XCA2 boot archive has a sorted, variable-length directory. The kernel, native linker and tmpfs resolve entries by full image ID. Loaded libraries use an iterative dependency walk and share only the reachable runtime metadata.

- XCBP major 2 carries a variable-size RAM inventory. Both UEFI packaging modes can supply high memory, including a kernel page-table root above 4 GiB.

- Physical memory uses sparse reference metadata and a list of nonempty 64-page bands in each allocation arena. Large gaps between RAM ranges need no page of counters for the missing frames.

- The supervisor sizes its instances, pending controls and dependency index from the [compiled service graph](docs/specs/services.md#compiled-service-graph). An optional application quota keeps service restarts independent of the number of ordinary jobs.

- Process records now grow on demand. A parent tracks its own children and the supervisor receives a FIFO of fork and exit events. `population` checks simultaneous families, shared wakeups, stale identities and memory transfers.

- Device records grow with live grants. A failed claim releases both the hardware reservation and any private storage before returning.
- Capability handles preserve a 64-bit slot and generation across grants, fork and interrupt delivery. Handle tables and port storage grow on demand.
- Thread records are allocated on demand. Join withdraws a TID before unmapping its stack. The payload and directory slot stay reserved until the CPU gives up its assignment.
- Address-space cancellation walks its own word waiters. Inserting and removing waiters reuses the existing hash bucket lock.
- IPC allocates one private delivery page per live thread. Only accepted requests occupy the active and queued lists.
- CPUs accept remote runnable threads in publication order. The FIFO, remote inbox and coalesced control requests no longer reserve a slot per potential thread.
- Deadline storage follows live waits. Remote cancellation removes the waiting thread's timer before a wake, migration or slot reuse.
- Ordered admission closes individual object gates, gathers arbitrary numbers of owners and checks only active CPU rows. A large shared wake can use ordered admission without a fixed process mask.
- Task IDs carry an independent generation in the high word. The supervisor tracks active children by full PID in a growing ordered index. Shell control, fork, join, cancellation and event sources use the complete 64-bit identity.
- IPC uses the current port binding for requests and a full thread identity plus a local sequence and credit for replies. Both delivery paths use the same frozen submission prefix and wait policy. Contended operations have one bounded retry loop.

- Multi-destination IPC can claim each mailbox once and share the ordered delivery loop. A conflict releases the claims before retrying.
- Ordered scheduling uses the existing blocking ticket queue. The lock profiler emits `XCSCOPE` records. The archive reader retains both earlier layouts and tracks the slowest worker's progress beside aggregate throughput.
- [Architecture review](docs/adrs/0011-simplicity.md) now includes independent validation workloads, isolated comparisons of added mechanisms and a deletion review at each stage.
- Scheduling and lifecycle changes drain only the affected process slots. Unrelated IPC, address waits and timeout delivery can continue. Shared word wakes verify the entire selected prefix before waking anyone.

- KVM guests with FSGSBASE on every CPU can update user FS and GS directly. Switching and fork preserve both live bases. Other configurations keep the MSR implementation.
- A blocked IPC or address wait prepares the success result locally. A successful handoff can post its peer using the first cache line of the thread record without writing the saved frame.
- Each CPU accounts for its own runnable threads. Remote posts avoid a write to a busy CPU's parking flag. An uncontested yield returns directly. A short wait can reuse the live FPU and FS state after checking identity, ownership and root residency.

- Short unaligned copies and overlapping moves use register-sized groups with bounded tails. The kernel and EFI adapter still use general registers only.

- IPC producers write directly into the submission or event slot they own. Publishing a request or reply avoids temporary records and clears fields from the previous use.

- Launch reserves a listener before loading its image. A failed launch releases the unpublished binding. IPC and timer lookup use a thread owner record that survives slot reset.

- tmpfs initializes one metadata page, appends without copying the previous prefix and validates the committed tree when the service restarts. Its private backing grant now spans 129 pages.

- Init separates immutable startup configuration, child registration, launch authority, lifecycle state and pending controls. Failed readiness acknowledgements and publication attempts retain the original deadline.

- The C++ event loop returns a ticket for each queued request. Cookies may repeat. The submission cursor is now 64 bits and each response carries its ticket without growing the ring pages.

- User services define separate typed wire operations. The recovery shell and loader depend on the public message layouts and startup slots without including service storage or driver internals.
- The recovery shell needs only serial. Operators can start tmpfs and echo from a working console after a failed probe. Init allocates volatile storage on the first tmpfs launch and keeps it across service replacements.
- A cached private address wait checks for the peer's store up to 16 times when the local run queue is empty. The pinned KVM trials include actual block counts.
- Sources and benchmark data are grouped by subsystem. Host models and QEMU drivers have separate test directories. xmake preserves kernel link order and boot program names independently of their paths.
- Process, thread, endpoint, capability and device state have distinct internal interfaces. Process teardown checks for outstanding device leases, requests and waiters before slot reuse.
- The scheduler separates CPU ownership, placement, clock events, address waits, IPC handoff, machine state and trap dispatch. Event waits share one rule for completion, backpressure and timeout.
- Memory handles prefer a CPU-local bank within the existing process quota. Creation and close can proceed without taking the VM lock or exclusive process control.
- Native `describe_handle` returns its metadata in registers. Rebuild the kernel and boot archive together. The C++ `inspect` interface is unchanged.
- Asynchronous requests to one peer can transfer memory capabilities in batches under the endpoint claims. Each grant keeps its own rights, generation and lifetime. The native statistics record grew by one counter.

### Fixed

- The service manager releases the inherited checkpoint handle after mapping it. A new mixed-load test checks background work and resource recovery through service outages.

- Shell recovery distinguishes an unavailable service from a disconnected manager. Replacing a terminal watch keeps its original timeout. A retiring foreground PID stays reserved through its exit receipt.

- The user loader can place a movable image below a fixed executable or interpreter near the top of the address space.

- Snapshots of resident pages now honor reduced access at construction. Exhausted startup storage and invalid program entries report distinct errors.

- The population test checks exact page return after the supervisor has consumed pending exit records. A parent can finish waiting while some of those records still own pages.

- Affinity queries return the status and CPU mask separately. A full 64-bit word can no longer be confused with a stale thread error.

- `forktest` now tolerates temporary process slot pressure while the supervisor drains exit notifications. The capacity test still verifies an immediate refusal at exhaustion.

- Relocating a PIE or shared object preserves the alignment residue of its TLS template even when it needs more alignment than the load segments.

- tmpfs constructs typed replies in place and compares bounded names inline. Reusing a file slot cannot leak an old suffix into the response.

- Release images use an explicit link order for the EFI adapter and native interpreter so filesystem enumeration cannot change their contents.

- A worker can exit from a C++ callback without leaking its registration. Process registration reports failure after the final drain and TLS stays available through module finalization.

- Synchronous clients refuse busy rings and preserve incoming notifications and unrelated events for the dispatcher. Timed retries share one monotonic deadline.

- Mailbox grants remain private until delivery. A fork of the receiver cannot inherit an undelivered grant.

- CPU-local handoffs check for the required runnable slot. The scheduler retires its saved thread pointer when releasing the assignment.

- Serial lines can span arbitrary message boundaries without losing the tail of a long report.

- Conditional ticket acquisition checks both counters atomically across wrap. Blocking-only allocator locks retain a single-store release.

- The parallel snapshot test waits for every worker to resume before each measured round, even on a busy host.

- Exiting a receiver thread cancels unread requests and returns their grants while preserving tokens already taken by the service.

- Native fork coordinates the C++ allocator and destructor registry while another thread is using them. The child can allocate and run its TLS and exit callbacks.

- Profiling captures a consistent prefix of immutable trace records while multiple CPUs append outside the scheduler.
