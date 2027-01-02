# Verifying xCore

Start with a working [build](guide.md). System tests use the same kernel,
programs and QEMU settings as the interactive shell. `locks/overlap`
uses the lock diagnostic kernel in a separate guest. The loader test adds
invalid programs to a private copy of the archive. The
[mixed test](benchmarks/coordination/integration/README.md) adds a
private client and checks progress through manager and service faults.
See the [comparison](benchmarks/coordination/integration/README.md#release-comparison)
for the paired KVM results and the remaining performance risks.

For work after 0.1.0 use the [architecture acceptance plan](plans/foundations.md#acceptance-and-stop-conditions)
and [runtime compatibility tests](plans/libc.md#verification). Record the
build mode, sysroot and actual compiler and linker inputs for each result.

Use [the storage gates](plans/resources.md) for device changes and the
[root and session gates](plans/root-volume.md) for files and identity. Keep destructive scenarios on private data volumes. Follow the
[hosted boundary review](plans/hosted-audit.md) for failure injection.

## Run the suite

```sh
xmake
XCORE_ACCEL=kvm xmake test
python3 -m unittest discover -s tests/scripts
xmake lint
```

Use KVM for development. Select the scenarios affected by the change,
for example `XCORE_ACCEL=kvm xmake test system/services`. If the guest
image, driver and inputs match a verified build byte for byte, reuse that
result. Guest tests and benchmarks default to KVM and fail if it is
unavailable. Request `XCORE_ACCEL=tcg` explicitly for a software fallback.
Interactive launchers still detect the accelerator by default.

For the freestanding CRT and heap, enable Clang undefined-behavior traps.
A failed check faults the guest process. The last two commands restore
the ordinary image.

```sh
xmake f -m release --runtime_ubsan=y
XCORE_ACCEL=kvm xmake test -j1 system/smp system/volume system/loader system/adoption
xmake f -m release --runtime_ubsan=n
xmake build system
```

Before a performance-sensitive change, preserve the current image and
driver. Follow the [paired KVM workflow](benchmarks/stabilization/README.md)
and compare with the [historical baselines](benchmarks/baselines.md).
Recheck recurring losses in isolation before widening the change.

For a source move, run `python3 scripts/check_layout.py --compile`.
The optional host check follows literal includes across kernel, user and
shared headers, reports cycles and dependencies on private implementations,
and checks local Markdown file links. The flag compiles each kernel, user
and public header in isolation with its freestanding Clang search paths.

| Test | What it checks |
| --- | --- |
| `contracts/boot` | XCBP records, the boot archive and adapter configuration |
| `runtime-contracts/elf` | ELF layout, dynamic metadata, relocations, TLS and bounded native entry records |
| `service-contracts/services` | Manifest validation, dependencies, simulated time, retries, graph checkpoint rollback, partial receipt replay, foreground reattachment and shutdown order |
| `task-contracts/coroutines` | Bounded frames, slot reuse, thread-local scopes, admission, full tickets, cancellation, deadline races and late CQ entries |
| `job-contracts/foreground` | Packed commands and operand grammar, exit before or after ETX, late acknowledgement, interrupt during manager recovery and a serial query across replacement |
| `descriptor-contracts/descriptors` | Lowest-free allocation, sparse descriptor numbers through INT_MAX, forked cursor pages, failed reservations and malformed replies |
| `block-contracts/virtio` | PCI capability bounds, queue exhaustion, out-of-order completion, index wrap and device errors |
| `session-contracts/sessions` | Parallel snapshot publication and lookup, revocation, retention budget and backoff |
| `account-contracts/accounts` | Enrollment, verifier, disabled users, group membership, corruption and update rollback |
| `ext2-volume/volume` | Six block and inode layouts, sparse data, indirect blocks, truncation, counters and offline e2fsck |
| `ext2-catalog/leases` | Unlinked inodes, service death, cold recovery, orphan checks and sparse storage release |
| `ext2-namespace/paths` | Traversal and permissions, hard and symbolic links, protected names and rename failure |
| `fat32-contracts/volume` | Mirrored allocation, long filenames, replacement, detached objects and failure injection at each write and flush |
| `tmpfs-contracts/publication` | Partial writes, deletion and reuse, fresh mounts, damaged metadata, capacity and archive protection |
| `serial-contracts/uart` | UART service queue and interrupt behavior |
| `ipc-contracts/ipc` | Ring credits, cancellation, mixed grants, stale slots, partial delivery, concurrent transfers, capability lifetime and reply tokens |
| `local-contracts/local` | CPU-owned FIFO, concurrent remote posts, deadline ordering, conversion and saturation |
| `quiescence-contracts/quiescence` | Disjoint process progress, queued writers, overlapping local readers, opposing transactions, binding changes and bounded extension |
| `shootdown-contracts/shootdown` | Translation invalidation, acknowledgment and departure |
| `registry-contracts/registry` | Concurrent directory publication, identity reuse, generation exhaustion and allocation rollback |
| `waits-bench/waits` | Address queue identity, FIFO operations, collision and growth traces |
| `vacancies-bench/vacancies` | Vacancy selection and reuse in sparse and dense sets |
| `growth-bench/growth` | Task directory growth, rollback and page return |
| `ownership/rollback` | VM rollback, reclamation and shared page publication |
| `index-bench/indexes`, `scheduler-bench/scheduler` | Compare range, ready and timer indexes with reference models |
| `pages-bench/pages`, `frames-bench/frames` | Validate page storage and frame allocator candidates |
| `locks/overlap` | Four CPUs, concurrent page-table walks during snapshots, measured after revocation in a dedicated diagnostic boot |
| `system/population` | Two complete runs of three waves with 137 children and 274 clients, stale handles, grant transfer and page return after supervisor collection |
| `system/block` | A private two-CPU driver client checks batched DMA, flush and restart, restores the marked scratch area and compares the whole image with its seed |
| `system/root` | Four CPUs, GPT and both ESP formats, enrollment and login, two users, permissions, cross-volume commands, service recovery, lost sessions, clean and interrupted reboot, offline checks |
| `system/identity` | A test issuer stops before and after publishing an account change. Check recovery without replay and persistence on the ordinary image |
| `system/rootio` | Authenticated sequential transfers, short operations, independent clients, open-unlinked files, resource return and [disk counters](benchmarks/storage/root.md) |
| `system/storage` | Four CPUs and a disposable FAT32 disk across three boots, service replacement during open-unlinked I/O, clean restart and read-only recovery after power loss |
| `system/mixed` | Sparse tmpfs growth, retained and unlinked files, [live clients across manager and service failure](benchmarks/coordination/integration/README.md), concurrent grants, snapshots, launches and exact return to the warm resource counts |
| `system/requests` | Four CPUs, ring pressure, local and admitted cancellation, grant ownership, foreground ETX, surviving background process and resource return |
| `system/libc` | Hosted C and C++ entry, allocation failure, callbacks, thread errno, UTC permissions, monotonic sleep, shared offsets, interrupted owners, reclamation and pthreads. The [LLVM configuration](specs/libc.md#hosted-c26) adds floating-point, STL, standard threads and exceptions across DSOs. |
| `system/services` | Cold boot with tmpfs, RTC and echo inactive, clock adjustment and recovery, failed probe, recovery from the same shell, storage retention, jobs, deadlines and repeated failures |
| `system/construction` | Alternate initial process, multi-page startup records, mapping and grant rollback, denied delegation, shared pages, snapshots and seals |
| `system/adoption` | Manager death with a live foreground process and a pending control, interrupted tickets, PID continuity, Ctrl+C and a queued command |
| `system/volume` | Two CPUs, split boot, [native tools](specs/coreutils.md), quoted and mapped operands, exact binary copy, tmpfs recovery, preemption, SMP stress and a second clean boot |
| `system/efi` | Four CPUs, embedded boot resources, heap page recovery, fork during finalization, callback exit, late TLS, parallel work and reclamation |
| `system/smp` | Eight CPUs, cross-CPU posting, translation revocation, migration, concurrent heaps, coroutine drain, independent executors and parallel stress |
| `system/topology` | Nine CPUs, physical IPI delivery, affinity inheritance and concurrent migration |
| `system/wide` | 65 CPUs and 512 MiB, word boundaries, invalid sets, fork, remote changes and last-CPU scheduling |
| `topology-contracts/xapic` | Enabled MADT records, physical ID limits and destination masks |
| `system/ram` | High physical memory, page-table root above 4 GiB and COW in a 5 GiB guest |
| `system/loader` | Truncated and incompatible ELF files, missing interpreter or library, a missing symbol and an invalid relocation, followed by valid launches |

The test and benchmark drivers run one guest at a time in each build
directory. Oversubscription
can prevent two snapshot walks from overlapping even when the guest
has made both workers runnable. KVM tests require an observed overlap
and work best on a host with at least two available CPUs. Host contract
tests can run in parallel with a guest.

Each guest test runs in a headless QEMU process. The [driver](../tests/qemu/guest.hpp)
sends serial commands, checks their echo and reads to the next prompt with a
deadline. The guest powers off through the supervisor. Look in
`build/<mode>/checks/` for the serial transcript and kernel log. For example,
`volume-kvm.serial.txt` contains the first session and
`volume-kvm-fresh.serial.txt` shows the new boot. These files are overwritten
when you repeat that test with the same accelerator and mode.

Before the repeated workload, `channels stress` sends batches of one
through sixteen messages. It forces timeouts, changes affinity, closes
a listener with unread grants, reopens it and rejects stale tokens.
The channel checks also send grants to separate endpoints and share
one server across clients. The host verifies that `ipc_grants` advances,
that the expected number of RPCs completed and that each latency
distribution is ordered.

The stress test runs two rounds of the application
suite and `smp stress`. Each stress run includes 32 rounds of shared
increments, affinity changes, thread-local data and destructors, IPC and
copy-on-write mappings. It checks counts for each CPU and compares live
processes, threads, free pages, memory objects, handles and outstanding
requests after each run. Each pass must advance the fork, copy and
per-CPU switch counters since the previous sample. Pinned workers pass
progress to their peers on every lap. A separate workload keeps three CPU-bound programs
busy on two CPUs and checks timer preemption.

### Fork and supervisor progress

`forktest` checks queue admission, mailbox grants, private and shared
pages, identity, IPC, late wait, faults and calling-thread state. It
also races fork against runtime locks and TLS cleanup. The
[quota checks](../user/tests/forkstress.hpp) reduce the launch budget,
fill it, require immediate refusal and admit a replacement after collection.
A stale child ID must fail. Stress covers at least 67 simultaneous child
slots and four combinations of parent exit, fault and orphan collection.
Only asynchronous progress and reclamation use bounded waits.
A parent can collect a process before init retires the last exit
receipt. Check deficits in the workload and exact page and object
counts after the shell observes foreground completion. The warm-up
crosses the same allocation high-water mark as the measured runs.

### Variable-width IPC

Run `holdout a`, `holdout b` and `holdout c` from the guest shell for
private exchanges, interleaved destinations and bursts. The
[acceptance procedure](benchmarks/coordination/acceptance.md) uses
three, five and seven vCPUs. The driver checks all client identities
and counts in the serial output. The offline verifier also checks
placements, batch boundaries, early progress, resource return and
individual timing records. Reuse of these published inputs tests
regressions. Reserve unseen inputs for independent validation.

## Release 0.2.0

The release check covers 29 host tests, 19 KVM system scenarios and
one separate KVM lock diagnostic. The largest affinity test used 65
vCPUs. Four snapshot walks overlapped in the instrumented guest.
The [native utility tests](specs/coreutils.md) include identical aliases,
cross-page file copies, mode preservation, interrupted jobs and session
inheritance. The [command comparison](benchmarks/system/coreutils.md)
records the effect of process isolation.

A source-only build using the pinned Monocypher archive reproduced
the kernel, boot archive, EFI application, ESP, all 23 native tools and
the two KVM drivers with matching cache settings. The offline and LLVM
sysroots passed header and ELF checks. The optional LLVM configuration
also passed the libc, root and FAT32 workloads. All boot artifacts stayed
identical when the user library selection changed.

The ordinary launchers ran on a disposable copy of the release disk.
The split image enrolled an account and saved a file. The embedded EFI
image logged into that account, read the file, copied it to tmpfs and
read it again after a manager restart. Both shutdowns passed read-only
e2fsck. These tests leave the distribution disk at first enrollment.
Fresh GPT images have independent filesystem identities and timestamps.

| Release file | Bytes | SHA-256 |
| --- | ---: | --- |
| `xcore.img` | 67,108,864 | `6a66ea1f46580dae556f137af455fb68cb76b71f994ea6e6dba12ae0104376aa` |
| `xcore.efi` | 1,901,056 | `962c47971b4f11960d166f9db1980f7da14ea7aff7b1ef33aa6e46c9fdf20e16` |
| `system.img` | 220,200,960 | `e41f643c86a4a74c273586c4c510319af0f828f82ca04af0c81cf34531d11378` |

## Reading the performance numbers

For thread and TLS changes, set `XCORE_WORKLOAD=lifegroup` or
`XCORE_WORKLOAD=transfer` when running the scaling or lock driver.
[Measurement boundaries](benchmarks/coordination/lifetime.md) describe
how to separate first entry, local rotation, cross-CPU migration and
parallel join costs. Keep lock instrumentation out of latency runs.

The volume scenario checks one complete measurement. To collect a series,
repeat `sysbench` and `bench` in the same interactive guest on a quiet host.

```sh
xmake f -m release
xmake
XCORE_ACCEL=kvm xmake test system/volume
```

The [benchmark](../user/bench/bench.cpp) pins its client to CPU 0. It performs 64
warm-up calls, measures 1,024 echo round trips with fenced TSC reads and
reports nearest-rank percentiles. It then submits groups of 1 and 16 requests,
draining each group before submitting another. Throughput counts successful
request/reply pairs per guest second. Each sampling window lasts at least
250 ms on the guest's monotonic clock, checked every 64 completions.

Run `deadlines` for sleep and IPC under CPU load, `deadlines fine` for
25–750 µs sleep, IPC and word waits, and `deadlines idle` for interrupt
counts during a 150 ms sleep. The first two report lateness in ns.
`system/smp` checks timestamp order on both sides of migration, rejects
early guest returns and measures the idle interval on the host. See the
[clock comparison](benchmarks/coordination/time/README.md) for source
selection, masking and reference measurements.

Two threads on CPU 0 each yield 4,096 times. The scheduling column divides
elapsed virtual TSC ticks by the change in the CPU's dispatch counter during
the timed loop. It includes system calls, other runnable work and timer
interrupts. This measures the full yield path. Neither the round-trip nor
the scheduling result is a wall-clock duration in nanoseconds.

### Reference run

These observations come from an x86-64 Arch Linux host with Clang, LLD and
LLVM 23.1.7, xmake 3.1.3, QEMU 11.2.0 and edk2-ovmf 202611. The KVM release
checkpoint `7cb7d8b` used q35, 256 MiB and two vCPUs with the host CPU
model. Treat the results as observations for this setup. The tests check
correctness and ordered percentiles without a throughput or latency target.

| Sample | p50 ticks | p95 ticks | p99 ticks | RPC/s (batch 1) | RPC/s (batch 16) | Ticks/dispatch |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 3,252 | 3,310 | 3,354 | 798,464 | 6,388,992 | 425 |
| 2 | 3,234 | 3,298 | 3,334 | 794,368 | 6,404,352 | 426 |
| 3 | 3,238 | 3,306 | 3,346 | 799,232 | 6,388,736 | 426 |

Both throughput columns count individual completed round trips per guest
second. For pinned multi-CPU comparisons and their limitations see the
[stabilization experiments](benchmarks/stabilization/README.md).
