# Root volume I/O

Run `XCORE_ACCEL=kvm xmake test -v system/rootio` in a release build.
The [fixture](../../../tests/qemu/root.hpp) starts a private GPT system disk
with OVMF, q35, VT-d, modern virtio-blk, four KVM vCPUs and 256 MiB.
It measures one enrollment, logout and login at the serial console,
then starts an [ordinary native client](../../../user/bench/storage.cpp).
The client has the same grants as another application of that user.
The test supplies a fresh secret outside the command line. It neither
records nor reuses that secret.

Warm up, then measure ext2 and tmpfs in both orders using two inputs.
Use the request sizes from the [earlier FAT32 trial](README.md).
Each direction transfers and verifies 192 requests. Small requests carry
96 bytes. Large requests carry 16 KiB. Queued reads post 16 small requests
before collecting the completions. Dual and mixed cases synchronize two
processes at phase boundaries. Each client has its own file and transfers
4 KiB at a time. A mixed pair uses both owners and reverses their roles.
Another pass times 64 explicit checkpoints after individual 512-byte
writes. The independent validation trace mixes 37, 513, 4093 and 12289
bytes. Its output stays out of the design decision.

The serial record contains guest start and end times and nearest-rank
P50, P95, P99 and maximum per-call latencies in ns. A queued latency
starts at the individual post. The flush interval includes the preceding
write, its latency samples cover only the checkpoint. Submission counts
include process setup, both directions and cleanup. They exclude the
final independent checkpoint and reporting. The host verifies the volume
counters, idle object counts and a clean offline `e2fsck -fn`. Host
caching is enabled. These are guest software measurements.

## First baseline

The first two orders each needed 23,964 submissions for a 3 MiB write,
readback and removal. Many individual 512-byte reads target group
descriptors, allocation maps, inodes and indirect entries already read
by the same owner. Compare one volume-local page of reusable metadata
sectors with the uncached owner. Require unchanged validation, immediate
writes, checkpoint barriers, alias coherence and rejection after failure.
Stop after testing the main and independent traces and the recovery
contracts. The older FAT32 trial retains its own baseline.

## One clean metadata page per mounted volume

Build A is `bf3310b`. Build B adds the [sector page](../../../user/services/ext2/disk.cpp)
and otherwise uses the same guest code and inputs. One page holds eight
512-byte metadata sectors. The owner scans eight tags and replaces a
slot in insertion order on a miss. Only the volume owner can write that
partition. Every write still reaches the original transport immediately.
A single-sector write updates a resident copy after success. A full block
write invalidates overlapping sectors, including those from an old indirect
table. A terminal error is checked before any hit. A fresh mount starts
empty. File payload blocks bypass the page.

[Samples](root.csv) give rates in MiB/s from completed bytes and elapsed
ns. The following pairs are the two orders, rounded independently.
Dual rates span the earliest start through the latest finish. Mixed
rates show the ext2 client. The [traffic table](root-cost.csv) includes
both processes in a pair.

| Request | Write A | Write B | Read A | Read B |
| --- | ---: | ---: | ---: | ---: |
| 16 KiB | 4.14 / 4.20 | 12.37 / 12.63 | 9.02 / 8.81 | 64.82 / 65.34 |
| 96 B | 0.107 / 0.099 | 0.490 / 0.512 | 0.180 / 0.172 | 1.51 / 1.53 |
| Two 4 KiB clients | 2.97 / 2.94 | 11.05 / 11.18 | 5.82 / 5.65 | 62.74 / 62.70 |
| 4 KiB with tmpfs | 2.86 / 2.78 | 10.98 / 10.96 | 5.38 / 5.85 | 62.89 / 62.64 |
| Varied sizes | 1.88 / 2.07 | 8.63 / 8.85 | 3.92 / 4.22 | 33.15 / 34.71 |

The 16 KiB case needed 6,758 / 6,759 submissions with B. Write P99 fell
from 5.53 / 8.11 to 2.89 / 2.86 ms. Read P99 fell from 4.93 / 3.86 to
0.36 / 0.40 ms. Queued read P99 fell from 9.44 / 11.26 to 0.99 / 2.62 ms.
Checkpoint timing varied. P50 went from 2.50 / 2.12 to 2.46 / 2.71 ms.
P99 here is the maximum of only 64 samples. It went from 5.83 / 2.73 to
2.90 / 3.89 ms. Keep the durability barriers.

Both builds returned to ten processes, ten threads, seven regions, 70
handles and zero outstanding requests. Idle free pages after warmup and
each order were 52,291 for A and 52,290 for B. One enrollment and login
took 52.2 and 22.9 ms in A, 44.0 and 24.2 ms in B, including the serial
exchange and verifier. Two orders in one boot per build are descriptive
samples. They support retaining this page and give no basis to tune
its replacement policy or the password cost.
