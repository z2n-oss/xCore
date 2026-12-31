# Verifying xCore

Start with a working [build](guide.md). The tests use the same kernel,
programs and QEMU settings as the interactive shell. The loader test adds
invalid programs to a private copy of the archive.

## Run the suite

```sh
xmake
XCORE_ACCEL=kvm xmake test
xmake lint
```

Use KVM for development. Select the scenarios affected by the change,
for example `XCORE_ACCEL=kvm xmake test system/services`. If the guest
image, driver and inputs match a verified build byte for byte, reuse that
result. The explicit setting fails if KVM is unavailable. TCG remains a
software fallback for hosts without hardware acceleration.

For a source move, run `python3 scripts/check_layout.py --compile`.
The optional host check follows literal includes across kernel, user and
shared headers, reports cycles and dependencies on private implementations,
and checks local Markdown file links. The flag compiles each kernel, user
and public header in isolation with its freestanding Clang search paths.

| Test | What it checks |
| --- | --- |
| `contracts/boot` | XCBP records, the boot archive and adapter configuration |
| `runtime-contracts/elf` | ELF layout, dynamic metadata, relocations and TLS |
| `service-contracts/services` | Manifest validation, dependencies, simulated time, retries, stale events and shutdown order |
| `job-contracts/foreground` | Exit before or after ETX, late acknowledgement, serial replacement and failed recovery |
| `tmpfs-contracts/publication` | Partial writes, deletion and reuse, fresh mounts, damaged metadata, capacity and archive protection |
| `serial-contracts/uart` | UART service queue and interrupt behavior |
| `ipc-contracts/ipc` | Ring credits, cancellation, mixed grants, stale slots, partial delivery, concurrent transfers, capability lifetime and reply tokens |
| `local-contracts/local` | CPU-owned FIFO and concurrent remote posts |
| `quiescence-contracts/quiescence` | Exclusive control and publication across eight concurrent CPU slots |
| `shootdown-contracts/shootdown` | Translation invalidation, acknowledgment and departure |
| `ownership/rollback` | VM rollback, reclamation and shared page publication |
| `index-bench/indexes`, `scheduler-bench/scheduler` | Compare range, ready and timer indexes with reference models |
| `pages-bench/pages`, `frames-bench/frames` | Validate page storage and frame allocator candidates |
| `system/requests` | Four CPUs, ring pressure, local and admitted cancellation, grant ownership, foreground ETX, surviving background process and resource return |
| `system/services` | Cold boot with tmpfs and echo inactive, failed probe, recovery from the same shell, storage retention, jobs, deadlines and repeated failures |
| `system/volume` | Two CPUs, separate files, shell and tmpfs operations, recovery, preemption, SMP stress, measurement and a second clean boot |
| `system/efi` | Four CPUs, embedded boot resources, applications, parallel work and reclamation |
| `system/smp` | Eight CPUs, cross-CPU posting, translation revocation, migration and parallel stress |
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
`volume-tcg.serial.txt` contains the first session and
`volume-tcg-fresh.serial.txt` shows the new boot. These files are overwritten
when you repeat that test with the same accelerator and mode.

Before the repeated workload, `channels stress` sends batches of one
through sixteen messages. It forces timeouts, changes affinity, closes
a listener with unread grants, reopens it and rejects stale tokens.
The channel checks also send grants to separate endpoints and share
one server across clients. The host verifies that `ipc_grants` advances,
that the expected number of RPCs completed and that each latency
distribution is ordered.
The second pass compares page counts after the initial demand faults.

The stress test warms the system, then runs two rounds of the application
suite and `smp stress`. Each stress run includes 32 rounds of shared
increments, affinity changes, thread-local data and destructors, IPC and
copy-on-write mappings. It checks counts for each CPU and compares live
processes, threads, free pages, memory objects, handles and outstanding
requests after each run. A separate workload keeps three CPU-bound programs
busy on two CPUs and checks timer preemption.

## Reading the performance numbers

Run the following on a quiet KVM host to collect three samples.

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
250 ms on the guest's 5 ms clock, checked every 64 completions.

Two threads on CPU 0 each yield 4,096 times. The scheduling column divides
elapsed virtual TSC ticks by the change in the CPU's dispatch counter during
the timed loop. It includes system calls, other runnable work and timer
interrupts. This measures the full yield path. Neither the round-trip nor
the scheduling result is a wall-clock duration in nanoseconds.

### Reference run

These observations come from an x86-64 Arch Linux host with Clang, LLD and
LLVM 23.1.7, xmake 3.1.3, QEMU 11.2.0 and edk2-ovmf 202611. The release
build used q35, 256 MiB and two vCPUs. KVM used the host CPU model and
multi-threaded TCG used the max CPU model. The two virtual clocks can differ.
Treat the results as observations for this setup. The tests enforce
correctness and ordered percentiles without a throughput or latency target.

| Accelerator | Sample | p50 ticks | p95 ticks | p99 ticks | RPC/s (batch 1) | RPC/s (batch 16) | Ticks/dispatch |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| KVM | 1 | 11,690 | 12,002 | 12,180 | 219,648 | 739,584 | 1,900 |
| KVM | 2 | 11,816 | 12,176 | 12,370 | 219,904 | 740,096 | 1,903 |
| KVM | 3 | 12,002 | 12,414 | 12,694 | 219,392 | 739,584 | 1,872 |
| TCG | 1 | 112,414 | 121,146 | 170,652 | 22,528 | 64,256 | 30,668 |
| TCG | 2 | 112,448 | 120,132 | 170,350 | 22,784 | 64,256 | 30,666 |
| TCG | 3 | 112,484 | 120,448 | 160,784 | 22,784 | 64,000 | 30,163 |

Both throughput columns count individual completed round trips per guest
second.
