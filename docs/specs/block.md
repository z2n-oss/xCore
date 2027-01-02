# Block storage

The [block driver](../../user/services/block/block.cpp) owns a PCI
function through `Slot::device`. The [ext2 owner](ext2.md) receives a
send handle to the driver's managed port in `Slot::block`. The driver
checks the kernel-supplied `Badge::block` even for metadata queries.
Applications, the shell, tmpfs and the identity service receive neither
grant. Disk file clients communicate with the volume owner through
`Slot::root`.

## Volume selection

Both [launchers](../guide.md#build-and-run) boot from one GPT disk.
The [host tool](../../scripts/system_disk.py) creates a 64 MiB FAT32
ESP, an unused 16 MiB Microsoft Reserved Partition and a 128 MiB ext2
root by default. Refreshing an existing `.xcore/system.img` updates
only its ESP. `XCORE_DISK` can select a different xCore image or
`none` for a diskless boot. Stop the VM before checking the image with
`python3 scripts/system_disk.py .xcore/system.img --check`.

The [GPT reader](../../user/services/block/partitions.hpp) works on
512-byte logical sectors. It checks the protective MBR, both header
CRCs, mirrored array contents and CRC, unique IDs and non-overlapping
usable extents. The two arrays each have a 1 MiB validation budget.
Exactly one Linux filesystem data partition supplies the relative
address range. Attribute bit 60 forces read-only access. Names and
partition order convey no rights. Firmware and reserved sectors stay
outside that range.

The driver can bind the whole disk only when startup policy explicitly
selects `raw` for the private [FAT32](fat32.md) or block test. A
protective entry or a GPT signature on either end rejects that mode.
A damaged map never triggers a fallback. Run
`xmake test block-contracts/virtio` for the boundary and corruption cases.

## Sector protocol

Use the [native client](../../user/client/block.hpp) with idle event rings.
One owner reuses a page of shared memory. The client splits large I/O into
chunks, sends a reduced grant with each request and carries one absolute
deadline through the operation. A service can drain its visible completion
batch before calling and send immediate replies while handling that batch.
An [exclusive call](runtime.md) leaves new arrivals in the service inbox.

The [protocol](../../user/protocol/block.hpp) also supports asynchronous
submissions. Clear unused arguments and the inline payload length.
All sector numbers and counts use units of 512 bytes.

| Operation | Request | Successful response |
| --- | --- | --- |
| `info` | Empty | Capacity in sectors, sector size in bytes, maximum sectors per request, flags |
| `read` | First sector, count and byte offset in a read/write grant | Sector count |
| `write` | First sector, count and byte offset in a read grant | Sector count |
| `flush` | Empty | Empty |

A missing or undersized mapping, an empty transfer or an out-of-range
extent fails before device submission. A read-only disk rejects writes.
The `flush` flag indicates explicit flush support. A flush waits for prior
operations to finish before reaching the device. Further data requests
report `busy` until the barrier completes. Ordinary data requests can
complete out of order. Order conflicting accesses in the caller.

An `info` request waits for earlier device commands and any pending
flush before returning capacity. This lets a replacement client start
its first mount read after all accepted writes from its predecessor
complete. While one open is waiting, further requests report `busy`.
The drain orders access. Only `flush` establishes durability.

One unsuccessful operation can leave earlier chunks committed. Cancellation
retires the reply obligation but cannot undo accepted I/O. Keep the granted
range private until completion. After timeout, retire a potentially shared
buffer instead of reusing it. The native client does this automatically.
Recover the higher-level operation before deciding whether to retry.

## Device ownership

The transport follows [Virtio 1.2](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html)
sections 2.7, 3.1, 4.1 and 5.2. The driver resets the device even after
firmware use, requires `VERSION_1` and `ACCESS_PLATFORM`, and selects
split queue zero. A single remapped MSI-X entry reports configuration
changes and completions. The driver drains the used ring on both sides
of interrupt rearming.

The queue table, rings and command headers fit one page. Each active
three-descriptor chain has one private staging page. The device receives
DMA addresses for that region only. Client mappings, tokens, deadlines
and completion bounds stay outside it. The queue has at most 64 descriptors,
so the maximum DMA allocation is 22 pages. The driver's local bound
provides backpressure independently of process and system capacity.

The driver waits up to one second for reset and retries unstable capacity
reads for up to one second. Each submitted command has a five-second
deadline. The default service manifest allows eleven seconds for driver
stop, covering an active command, one pending flush and dispatch. The
[disk owner](../../user/services/files/owner.hpp) limits admission of a
completion batch to five seconds. Each accepted operation has its own
five-second deadline. The manifest allows 21 seconds for volume shutdown
to cover lease collection, admission, an active operation, the final
checkpoint and dispatch. A device lacking flush support limits the
mount to read-only access. An I/O error fails its request. A malformed
completion, stalled device or changed configuration ends this instance.
The supervisor can start a fresh instance. The kernel must quiesce DMA
on lease loss even when the driver cannot reset the device.

## Verification

`XCORE_ACCEL=kvm xmake test system/root` exercises both boot layouts
and the firmware handoff to the isolated device. The fixture checks
that guest filesystem edits stay within the root partition. Use
`XCORE_ACCEL=kvm xmake test system/block` for the independent raw-device test.

[Host contracts](../../tests/host/block.cpp) exercise PCI capability
bounds, badges, transfer ranges, queue pressure, out-of-order completions,
16-bit index wrap and malformed device output. The ordinary
[self-test](../../user/tests/selftest.cpp) checks that it lacks the disk
grant and that a timed exclusive call retires its ticket exactly once.

Only run [blocktest](../../tests/qemu/blocktest.cpp) in a private test
archive in place of the filesystem service. Use a disposable image with
32 scratch sectors outside the volume followed by one final sector
containing ASCII `xCore blocktest scratch v1` and zero padding. The test
checks the entire marker before writing. It performs batched and
multi-page I/O, verifies grants and flushes, restores the scratch area
and announces readiness only after successful readback.
