# Native storage and FAT32 traversal

The FAT32 service used to walk from the first cluster for a write length
check, repeat that walk to reach the data, and start over on each read.
One verified position per open file identity lets later operations resume
from a known prefix. The position shares 16 bytes with lease metadata on
a different record kind. The release executable gained 752 bytes of code.
Its static data and the number of catalog entries per page stayed the same.

For a 3 MiB write and read, **system-wide submissions fell from 18,151 to
4,803 in both orders**. Grants fell from 18,148 to 4,800. The service still
checks the directory locator, walks all unverified links and validates the
suffix before mutation. Cutting or freeing a chain invalidates positions
across the volume. Owner recovery clears all positions. A failed disk
disables reuse.

## Four-vCPU KVM results

[Timings](native.csv) and [resource counts](traffic.csv) compare A, the
baseline, with B, the same build plus the traversal change. The table
gives FAT32 MiB/s for each of two inputs, rounded separately. Dual rates
combine two processes, mixed rates show only the FAT32 client.

| Requests | Write A | Write B | Read A | Read B |
| --- | ---: | ---: | ---: | ---: |
| 16 KiB sequential | 4.44 / 4.28 | 18.04 / 17.89 | 8.59 / 8.80 | 35.39 / 38.10 |
| Two 4 KiB clients | 2.03 / 1.96 | 6.29 / 6.53 | 4.57 / 4.69 | 16.89 / 17.21 |
| Alongside tmpfs | 3.10 / 3.07 | 6.62 / 6.58 | 8.20 / 7.52 | 17.31 / 16.93 |
| Unaligned sizes | 2.75 / 2.99 | 5.58 / 5.90 | 6.58 / 6.60 | 11.04 / 12.13 |
| Interleaved files | 3.49 / 3.48 | 9.37 / 9.10 | 8.34 / 8.17 | 21.84 / 21.56 |

16 KiB write P99 went from 6.86 / 7.44 to 1.60 / 3.98 ms. Read P99
went from 4.95 / 5.92 to 2.27 / 0.52 ms. FAT32 sync P50 stayed near
3.2–3.5 ms, with 64 calls per order. The primary runs returned to nine
processes, nine threads, six regions, 57 handles and zero requests in
flight after warmup and each order. Free pages were stable at 50,929 in
A and 50,930 in B. The 16 KiB case used 1,548 pages at the post-write
sample in each build, including client buffers.

**Controls and limits.** Reverse reads still start at the head. They
lost 5–6% on the first fragmented run. Small 96-byte writes recorded
P99 of 0.61 / 0.58 ms in A and 1.66 / 3.37 ms in B. A second check
reversed build order and changed the seeds. Reverse rates changed by
+6% / −1% and small write P99 was 0.613 / 0.572 ms in A and
0.590 / 0.572 ms in B. Both controls had identical submission and grant
counts within each comparison. Per-call samples confirmed the second
check's percentiles. The initial losses did not recur consistently.
Some individual tails still rose, including a forward read in the second
fragmented control. These short runs cannot establish tail equivalence.
The unchanged tmpfs also varied across boots. No parameters were tuned.

## Procedure

Use release snapshot `e5e4b63` with only `user/client/file_io.hpp` from
`dd9b16e`. Build once per variant with Clang 23.1.7 and xmake. The
`system/storage` harness used QEMU 11.2.0, q35, four KVM vCPUs, 256 MiB,
a private OVMF snapshot, VT-d interrupt remapping, modern virtio-blk and a
new disposable 64 MiB FAT32 image. Host caching was enabled. No CPUs were
pinned. These measurements include guest IPC and block service costs.
They do not predict physical disk throughput.

A temporary guest fixture used ordinary file leases and native calls on
`/tmp` and `/data`. All reads verified their contents. Within each pair,
the fixture, kernel, block and tmpfs binaries were identical. No raw disk
authority was granted to the client.

1. **Primary, A then B.** Warm with 16 calls, then run once per mount
   order with distinct inputs. Issue 192 calls per direction of 96 B,
   16 KiB and a held-out mix of 37, 513, 4093 and 12289 B. For dual and
   mixed cases, gate two processes at each phase and issue 192 calls of
   4 KiB per process on separate files. Mixed exchanges parent and child
   mounts. Queue uses 12 batches of 16 asynchronous inline reads. Time
   sync separately after each of 64 extending 512 B writes.
2. **Fragment, A then B.** Alternate two growing files in 192 chunks of
   2 to 24 sectors, then verify both forward and in reverse chunk order.
   Sync between growth and reads. Use two fresh seeds.
3. **Control, B then A.** Change the fragment seeds and precede each run
   with 512 transfers of 96 B in each direction. Record individual small
   and reverse call latencies outside the timed loops.
4. **Recovery.** Run the ordinary storage suite separately. FAT32 and
   block replacement, open leases, graceful reboot and dirty read-only
   recovery passed. Host ASan and UBSan volume tests covered interrupted
   writes, reuse, shortened and cyclic chains, restart and orphan LFNs.

All columns prefixed `a_` or `b_` refer to the respective build. Rates are
MiB/s except sync in calls/s. Guest elapsed time spans each transfer loop.
Sync uses summed sync times. Dual elapsed time runs from the earliest start
to the last finish, with the larger of the two client values at each
nearest-rank percentile. Primary traffic spans a whole case including
setup, both directions and cleanup, excluding reporting and the final
sync. Live pages are the decrease in free pages after the parent writes.
Fragment and control traffic brackets each operation separately. Blank
cells indicate measurements outside that scope.
