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
