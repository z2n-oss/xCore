# Capacity, identity and ownership

This is the P0 work immediately after [C2](concurrency.md). It takes
precedence over tuning task retirement, IPC, TLS, clocks and services.
The [C2 checkpoint](../benchmarks/coordination/acceptance.md#decision-and-remaining-costs)
is the small-system control. Preserve its per-lane costs along with
its throughput. The [design rule](../adrs/0011-simplicity.md) applies
to each change here as well.

## Why resizing a table is insufficient

At `a75eed8`, adding a process would change the mask in every scheduler
participant, the stride used for every PID, the interpretation of reply
tokens and the size of every parent's child set. Another thread would
change every CPU's FIFO, deadline tree and notification arrays. The
same values reach tests and services through assumptions about PID
distribution, object pressure and the number of tracked clients.

Separate five decisions.

1. **Storage.** Provide pages as objects become live. An object that
   other CPUs can reach has a stable address. Allocation failure unwinds
   the draft before any externally visible publication. Account for
   directory storage separately from live payloads.
2. **Identity.** Use a 64-bit name with an index and a generation.
   Reserve zero and the signed error range. The generation survives
   reuse. Never derive a stride from a configured limit. Reject an old
   name after replacement, including after a directory segment grows.
3. **Lifetime.** A name selects what to check. A running CPU, ready
   queue, accepted request or explicit guard pins the corresponding
   object. Unpublish before releasing the last reference. Reuse only
   after all outstanding CPU and queue obligations have ended.
4. **Synchronization.** Protect the objects involved in an operation.
   An unrelated segment created later must require no change to the
   coordination protocol. Cover unbounded teardown incrementally.
   Keep global exclusion for genuinely global observations.
5. **Policy.** Distinguish a quota refusal from allocator failure,
   malformed input and a full queue. Account at the owner. A process
   with spare quota can still encounter physical memory pressure.
   Never embed an administrative limit in a token or an index format.

## Inventory at the C2 checkpoint

| Area | Coupling or physical constraint | Replacement or review |
| --- | --- | --- |
| Task registry | Arrays of 32 processes and 96 threads, a 16-thread process limit, pointer subtraction and modulo reuse | Segmented registry, stable cells, independent generation and explicit budgets |
| Scheduler and SMP | Whole-machine process mask, one row per possible CPU, eight-bit FIFO links and load, whole-table deadline and notification bitmaps | Object-scoped admission, owner queues, active deadlines and coalesced posts |
| Lifecycle | Slot bitmaps for children, members, word waits, births and exits | Intrusive membership at the owner, an event queue and direct identity lookup |
| IPC | A 5/7/4-bit token split, per-possible-thread delivery records, mailbox size derived from CPU count | Full origin identity plus request sequence and local credit, backing owned by a live queue, local backpressure |
| Capability | 48 entries in fixed banks, eight-bit index, fixed port pool | Stable, independently growing banks and ports, generation-checked handles, ordered growth when nonblocking capacity runs out |
| CPU | ACPI stops at eight, eight-bit xAPIC logical destinations, packed shootdown mask, static CPU-local arrays, fixed statistics and affinity | Separate discovery, online set, addressing mode and affinity representation. Check logical and physical delivery, boot policy and unsupported hardware explicitly |
| VM and boot | A 4 GiB physical map, fixed range list and whole-PFN bitmap. Area index already spills into an ordered tree. Shared objects already use sparse pages | Firmware-supplied ranges, sparse frame metadata and group summaries. Preserve low bootstrap requirements separately |
| Services | Supervisor child table with 64 records, PID hash based on that count, boot manifest and policy masks, foreground IDs and retained replies | Single-owner growing records, stable enumeration and independent service policy. Preserve recovery on allocation failure |
| Runtime, protocols and tests | PID, TID, handle and token narrowing, fixed stress populations and hardcoded exhaustion results | End-to-end 64-bit transport, malformed IDs, allocation pressure and real boundary crossings |
| Local bounds | Page size, SQ and CQ depth, message size, hardware descriptor fields, handoff scratch and per-operation batches | Verify the bound follows from the unit of work or hardware. A local batch limit cannot cap the number of live objects |

## Sequence and acceptance

- [x] **P0.1 Identity.** Move task names, handle transport and reply
  origins across the ABI without truncation. Keep both rings within
  one page each. Exercise high generations, stale replies, rejection,
  transfer, cancellation, fork and service management.
- [x] **P0.2 Directory and admission.** Compare a free-segment list
  with a hierarchical bitmap. Consider sparse, block-keyed containers
  for non-dense membership. Test empty, dense, sparse and churned
  segments. Keep scheduling scopes independent from identity width.
  Test concurrent publication, refusal, teardown and unrelated progress
  under delayed ownership. A failure to grow cannot lose an old object.
- [x] **P0.3 Task storage.** Allocate payloads on demand. Replace
  whole-machine membership sets and CPU queues. Test more than 32
  simultaneous processes and 96 threads, over 16 siblings, delayed
  messages and deadlines after reuse, join, exit, migration, stop and
  accounting against the same policy before and after growth.
- [x] **P0.4 Capabilities and services.** Cross the old port, handle
  and supervisor limits. Test grant rollback, duplicate delivery,
  service restart, foreground cancellation, process listing and
  orderly shutdown with many children.
- [x] **P0.5 Machine resources.** Check sparse and high memory,
  range handoff, CPU discovery, shootdown targets and affinity beyond
  the old limits. Test small and larger machines, allocation failure
  and reclamation after peak pressure.
- [x] **P0.6 Review.** Compare identical logical workloads at small
  scale before and after growing the registries. Separate unavoidable
  work proportional to live objects from scans of empty capacity.
  Measure direct lookup, creation, retirement, IPC, scheduling, p99,
  per-client progress, memory per live object and retained metadata.
  Check fault recovery, run sanitizer and lint checks and remove unused
  mechanisms. Resume [C3](concurrency.md#c3-order-of-experiments) only
  on the new ownership model.

Use KVM for development. Freeze a separate validation load before
choosing an index or admission mechanism. Record incompatible ABIs
and compare the same workload source, machine and drivers. Preserve
older images and raw inputs. Reuse identical test artifacts.

### Final capacity checks

1. Use the four frozen directory implementations with the same release
   archive and drivers. Compare direct-tier reuse, a smaller gate and
   their combination with the original. Run the host storage harness on
   compact and dispersed live sets. Separate directory cost, payload
   pages and the work of finding a free slot.
2. Raise the integrated population test to 137 children and 274 client
   threads. The peak must grow both directories even with the smaller
   gate. Validate stale identities and three rounds of reclamation.
   Use the same KVM image in paired fresh boots with and without the
   growth step. Warm the target workload in both. Compare small IPC
   batches, grants, thread lifetimes, local dispatch and service work.
   Check steady resources separately on each side. Permanent identity
   pages are expected to remain after a peak.
3. Freeze the selection before independent traffic and check per-lane
   progress alongside pooled timing. Reject special cases for the
   benchmark. Separate hardware masks from error status and test both
   sides of the 64-CPU boundary. Complete the capacity and deletion
   audit before changing admission for C3.

## Verification

**P0.1 task identity** The first generation already sets the high word. The initial KVM run caught a 32-bit payload builder in the channels check. Corrected it and reran all three affected cases. The service, foreground, IPC and local host contracts and KVM services, requests, SMP and volume checks passed. The child index test includes 4,096 PIDs sharing low bits and randomized removal and reinsertion against an ordered reference.

**P0.1 reply tokens** Both words survive submission, rejection and delivery. The tests alter each of 128 bits and check that the original request still completes. The seven relevant host and KVM cases passed. The IPC contract passed TSan, ASan, UBSan and leak checks. The 16-entry rings still occupy one page each.

**P0.1** Transport is complete. Both ring entries occupy 248 bytes and the completion page fits exactly. The IPC suite covers 65,537 stable handles, exhausted generations, concurrent insertion and removal, 257 retained ports, a grant batch spanning segments and failed growth. TSan, ASan, UBSan and leak checking passed. Nine of ten host and KVM checks passed initially. One four-CPU foreground transaction reduced free memory by a page. Running the same transaction twice showed 52,097, 52,096 and 52,096 free pages. The test now compares two complete transactions at the same peak occupancy and passed. The guest also checks 273 live handles and rejects a modified high word. The handle portion of P0.4 landed with transport so the first guest generation exercises the high word.

**P0.2 index** The [index study](../benchmarks/coordination/capacity/README.md) selects an intrusive list of groups with one 64-bit word each. Six separate burst cases confirmed the choice. The same record preserves the first 72 KVM boots against C2. The identity build has reproducible transfer, cross-CPU and mixed-service regressions. Acceptance remains open.

**P0.2 directory** The new task registry uses the same radix tiers as the handle table. It retains only stable metadata pages across reuse. A writer initializes each complete segment before release publication. Host checks cover two radix transitions, failure at each allocation in the new suffix, shuffled reuse without an allocation, exhausted generations and four readers during growth to 131,075 entries. The release host, TSan, ASan, UBSan, leak checks and IPC contracts passed. Production tasks still use the old backing until the scheduler conversion.

**P0.2** The old 32-bit exclusion set has been removed. Each CPU publishes its active object keys. The ordered writer groups gate closures before scanning the CPU rows. Local entry is bounded by a submission prefix. Teardown and ordered wake do not share that bound. Host tests cover a sparse set of 2,049 simultaneous closures, a late reader, a refused extension at the local bound and reopening. The quiescence, local and IPC checks passed under TSan, ASan, UBSan and leak checking. KVM requests, services, SMP and volume passed. Stable gate placement moves to the registry with process allocation in P0.3.

**P0.4 device inventory** The audit found a separate 64-device pool. Replaced it with writer-owned metadata slabs. The integrated IPC contract exercises 304 live devices, overlapping ranges, sparse returns, IRQ alias rejection and rollback under quota and allocation failure. The host check and KVM service recovery passed.

**P0.3 deadlines** A CPU now owns an intrusive heap of active timers. The host test covers 4,097 nodes and a second cross-CPU test checks remote removal, migration and immediate reuse. KVM requests, SMP and services passed. The host replay identified higher local costs than the historical tournament. The [study](../benchmarks/coordination/capacity/README.md#active-timers) records the outstanding comparison.

**P0.3 runnable queues** The runnable FIFO and remote inbox now share an intrusive hook. A separate hook tracks ordered control requests. Publication never dereferences a sampled head. Control consumes the inbox before touching the FIFO and withdraws a request before releasing its assignment. Tests exercise 521 nodes, duplicate requests, concurrent posting, parking, cancellation, migration and reordering. The local contracts passed TSan, ASan, UBSan and leak checking. Five KVM suites passed including SMP and foreground cancellation.

**P0.3 delivery** Removed the machine-wide outbox array. Queue installation allocates the kernel-only event page before publishing the user rings. The host IPC checks include page allocation failure and sequence exhaustion. KVM requests, EFI, SMP and services passed. The process payload is 3,904 bytes and a thread is 2,368 bytes before replacing task membership.

**P0.3 word cancellation** A process indexes its active word waits under the same bucket locks used for publication. The last whole-thread signal table is gone. Four concurrent writers inserted and removed 4,097 wait nodes and verified sparse cancellation. The local and IPC suites passed normally and with TSan, ASan, UBSan and leak checking. KVM requests, SMP and volume passed. The [120-boot KVM comparison](../benchmarks/coordination/capacity/README.md#admission-and-scheduling-checkpoints) covers the preceding gate, timer and ready queue checkpoints.

**P0.3 threads** The kernel allocates a payload page for each live thread, uses its directory cell for reply and timer lookup and follows the owning process's member list for stop and cleanup. An exiting CPU withdraws a joined TID before unmap but keeps the assignment and payload until departure. The host IPC fixture now crosses slot 128. The local and IPC suites and KVM requests, services, SMP and volume passed. The process-local policy and global process storage remain to be converted.

**P0.3 budgets** The launch policy separates thread, child, handle and queued-message budgets from storage. A process can lower its own task limits under its existing VM and scheduler ownership. KVM SMP passed three waves of 138 simultaneous threads, stale affinity, exact warm page recovery, fork inheritance and rejection above quota. Host IPC passed a zero-budget rendezvous and a custom three-batch budget. Host registry failure injection covers storage exhaustion separately.

**P0.3 Task storage** Processes now have stable directory gates, disposable payloads, direct-child links and a FIFO for supervisor delivery. Process and thread payloads use 3,840 and 2,368 bytes on this target. The 4-CPU KVM population check held 40 children, 80 clients and 24 local workers for three waves with 240 grants. The 8-CPU SMP run exhausted an explicit budget of 67 children, kept every other child live during replacement and verified exact warm recovery. Requests, volume and service recovery passed. The host IPC test exposed a missing base value initialization in its new fixture. With that fixed both local and IPC passed normally and under TSan, ASan, UBSan and leak checking. An analyzer warning prompted the parent to supply its own child list and check the back pointer before unlinking. Both affected KVM suites, all 115 header checks and xmake lint passed.

**P0.4 service graph** Compiled XCSU version 2 stores the actual graph, topological order, sorted names and an optional application quota. The console continues to require only serial. Init builds instance storage, reverse edges, deadline minima and pending records from validated counts. A host exercise covered 2,048 prerequisites, a deep chain, 129 active controls, bad references, quota and allocation rollback. The service-only KVM fixture added 97 manual jobs. It launched the last one, then exercised service faults, console control and shutdown. The service contract, service recovery, population and SMP passed.

**P0.4 Capabilities and services** The supervisor owns attached AVL records, a private RAII owner holds a detached record, and unchanged subtree height or deadline minimum stops propagation. The service contract passed normally, with TSan, ASan, UBSan and leak checking. KVM services, population and foreground requests passed after the ownership change. Separate capability tests cover large handle and port counts, grant rollback, exhaustion and duplicate replies.

**P0.6 early measurement** The [135-boot decomposition](../benchmarks/coordination/capacity/README.md#separating-the-identity-changes) verified five revisions and made the grant, cross-CPU and thread lifetime costs visible. The raw archive is sealed. The ledger now includes all three P0 comparisons. Verified the complete history against artifacts and passed 19 host script tests including mixed lock-report widths. Keep the losses open until architectural isolation and confirmation on other workloads.

**P0.4 supervisor measurements** The [648 host observations](../benchmarks/coordination/capacity/services.md) retain all input sizes and secondary seeds. Compared the actual headers against the measured graph and registry sources. The xmake target reproduced all 50 operation checksums on the first seed. The new AVL costs more for small replacements and full listings. Keep the 1,021-entry query difference open. The wide-fan-out counter made a separate stop case slower and was discarded.

**P0.4 shutdown review** Merged the reverse shutdown cursor into the dispatch loop. Every path to a state lookup now selects a rank explicitly. The host service state machine and KVM service recovery with ordered shutdown passed after this cleanup.

**P0.5 frame availability** The allocator seeds 64-page bands for actual usable PFNs. An arena links only bands that can satisfy a request and zeroes the acquired frame after dropping its lock. The supervisor root maps reference counts and availability metadata only where the firmware supplied usable RAM. Ownership contracts passed sparse allocation, mixed return and 1,025 live regions. KVM EFI and population passed under the existing boot handoff. This checkpoint keeps the legacy arena count pending CPU discovery.

**P0.5 high memory** XCBP major 2 moves the normalized, sorted inventory out of the fixed header. Host contracts covered 641 shuffled padded records, invalid layouts and high ranges. The 5 GiB KVM boot installed a supervisor root at 0x1bffff000, reported 1,296,085 free pages and passed demand-zero, sparse VM and fork tests. The volume and self-contained EFI suites passed. The preceding [84-boot allocator study](../benchmarks/coordination/capacity/README.md#physical-frame-bands) shows higher dense p99 in every pair. Keep this open alongside the IPC and lifetime losses.

**P0.5 boot directory** XCA2 validates one sorted directory. A host repack added 4,097 names. A host model using real ELF data covered 260 loaded modules, cyclic dependencies and allocation and seal rollback. Placing the scratch file index first touched one page instead of two for three modules at 42, 305 and 4,139 entries. Dense chains through 260 modules touched the same page counts. The model measures host residency only. The loader-only KVM archive placed 257 extra entries before the programs. Boot, runtime, service and tmpfs contracts passed, as did KVM loader, EFI, volume, RAM and service recovery. The supervisor driver preserved all 50 seed-one checksums. Analyzer diagnostics prompted an explicit nonzero benchmark precondition and element construction in service storage. Targeted clang-tidy passed. Repeat the full project check after the CPU migration.

**P0.5 statistics** Separated full-width per-CPU samples from the exact aggregate result. The shared clock supplies the online count. The host test covered counters past bit 32 and rejected out-of-range IDs before narrowing. The local contract, 8-CPU SMP and volume passed. The Shell still prints one line per CPU.

**P0.5 workload sizing** Private buffers grow with participating threads. Forked peers use offsets relative to each shared column, so aliases need no fixups. Counted phase gates check excess arrivals and wake on the last arrival or cancellation. Single-page probes preserve each pair of related values. KVM SMP and volume passed on the same build as the scaling driver.

**P0.5 platform and VM** The xAPIC adapter validates destination and redirection widths. APs enter their final root before touching the boot-allocated stack. Frame arenas, VM pools and counters follow discovery. Host fixtures exercise 257 CPU owners and 513 shootdown participants, sparse target words and late acknowledgements. Six host suites, 5 GiB KVM and 8-CPU KVM passed. Ownership and shootdown passed TSan, ASan, UBSan and leak detection. Profile, index and page drivers built with wide trace keys. Boot still checks the scheduler's previous limit before dispatch.

**P0.5 subsystem rows** Scheduler owners, admission, IPC batches, capability deltas and optional lock counters now allocate exactly the online rows before first use. Only one non-preemptible operation owns an admission row. The row retains one caller plus one destination per SQ entry. Local, quiescence, IPC, KVM population and request checks passed.

**P0.5 wakes** Parked state belongs to the individual CPU. Wake requests coalesce at the issuer and visit only the linked nonempty words after the final guard. The first attempt shortened the bucket field and the existing migration test caught truncation of bucket 256. The final aligned 64-bit snapshot has a full 32-bit timer owner and the original 16-bit bucket. The cold virtual address moved off the first line. The thread object remains 2,368 bytes. The host now covers 513 wake rows and 32-bit timer owners. KVM SMP, population and a four-CPU lock-profile contention run passed.

**P0.5 Machine resources** The platform guard is gone. A 16-bit logical ID covers all 65,536 values. A separate armed bit lets a 32-bit wait snapshot retain the full ID. Affinity and TLB words share an inline word and directly indexed spill storage. The thread layout stays at 2,368 bytes. Host fixtures now check the full range and every allocation failure for a 65,536-CPU root. The first host model assumed the old allocation count at 257 CPUs. The new check covers both sides of that spill. The affinity fixture also needed to initialize wide storage before simulating a wide machine. On one KVM image nine CPUs completed 576 migrations. A 65-CPU boot scheduled CPU 64 and verified bit 63, multiword inheritance, fork and rollback. The 2, 4 and 8 CPU system, request, population and SMP cases passed. The nine-CPU lock profile passed. TSan, ASan, UBSan and leak detection passed for ownership, shootdown, IPC, local scheduling and admission. Twenty comparison tool tests and all standalone headers passed.

**P0.6 width audit** The [width review](../benchmarks/coordination/capacity/widths.md) records measured layouts and reasons for keeping wider counters. VM areas fell from 120 to 112 bytes and the retirement record from 592 to 584. The supervisor initializes each scalar table once. VM rollback, services, EFI, high memory and host service checks passed. The 5 GiB KVM check also rejected high bits on protect and seal, and invalid access bits on map. The project lint run completed 172 translation units.

**P0.6 wake comparison** The [two KVM series](../benchmarks/coordination/capacity/wakes.md) cover 144 boots. The compact and inline layouts did not sustain a general improvement. Keep the existing linked rows. The history check verified the artifacts for all six reference entries. The post-growth host harness and isolated alternatives are preserved for the remaining capacity review.

**P0.6 growth and affinity** The 137-child population test passed on
KVM with three waves of 822 transfers in total. A fallible peer query
now returns its status separately from the CPU mask. The live all-ones
mask and a retired TID are distinct. Volume, topology and the 65-vCPU
wide case passed, including the raw register and syscall checks.

The initial post-growth comparison stopped on a page mismatch.
Diagnostic replays of both the original and compact directories
recovered two or three *more* pages in the second wave. The other
resource counts matched. The exit FIFO can retain a zombie after
parent collection. Keep object checks inside the waves and compare
the page totals outside after supervisor collection. Two complete
runs of three waves passed on KVM.

**P0.6 completed.** [Growth and matched-layout measurements](../benchmarks/coordination/capacity/README.md#keeping-small-jobs-local-after-a-peak)
select direct segment reuse. Keep linked wake targets and the current
frame return algorithm. Directory operations follow a key or a nonempty
group. Fork still has to preserve generations for a parent's allocated
handle segments. Teardown also visits those segments. Neither normal
lookup nor reuse walks the high-water mark. A payload costs one page
while live. Generations and stable cells survive retirement. Local
ring depths, per-word bitmap widths and service resource budgets do
not impose a machine-wide task count.

The registry passed TSan, ASan, UBSan and leak checks. The registry
and growth contracts, six KVM system tests covering population, SMP,
services, requests, topology and wide affinity, and lint on 172 units
passed. The independent wake check passed on 2, 9 and 65 CPUs. Keep
the pressure on C3 to recover creation, IPC and mixed workload losses.

## Agent handoff

The earlier archive at `artifacts/benchmarks/checkpoints/20261231T130920Z/`
holds the four original images and sealed wake inputs. The selected
capture is `development/20270101T130602Z/p06/screen2/direct` under
`artifacts/benchmarks/`. See [local storage](../benchmarks/baselines.md#local-storage)
if the capture has moved into an archive. The wake inputs have now
been used. The [C3 validation workload](../benchmarks/coordination/ownership/README.md#concurrent-siblings-in-one-address-space) is now a regression input.

The [initial tmpfs format](../adrs/0003-tmpfs-lifetime.md) bounds one
RAM tree to 64 slots with two 4 KiB banks per file. This is a limit
of the file service in 0.1.0. [ADR-0020](../adrs/0020-storage.md) replaces this format. The archived `work-capacity-user/tmpfs/NOTES.md`
describes a possible larger format. Before growing the backing store,
provide a way to report `no_memory` before publication and handle a
partially populated range. Preserve the VM emergency reserve for new
shared pages even for a system service. Existing pages must remain
remappable.

The fixed-slot C3 trials in [the lifetime record](../benchmarks/coordination/lifetime.md)
are evidence for ordering and costs. Their fixed-size slot pool and
96-slot exhaustion assertions are superseded by this plan. Carry forward
the last CPU departure requirement, the stale timer check, and the
queue ownership requirement for a quiet exit.

The [C3 study](concurrency.md#c3-order-of-experiments) uses growing registries throughout.
