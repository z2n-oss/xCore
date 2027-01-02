# The ext2 root

The normal QEMU machine boots from a [GPT system disk](../guide.md).
The 64 MiB EFI System Partition contains the firmware files. A 16 MiB
Microsoft Reserved Partition stays unused. The 128 MiB ext2 partition
holds the writable root including the [local account database](identity.md).
The firmware partition and the directory named `/boot` have different
owners and lifetimes.

| Name | Owner | Survives reboot |
| --- | --- | --- |
| `/`, including `/home` | [ext2 service](../../user/services/ext2/ext2.cpp) | Yes, after a successful checkpoint |
| `/tmp` | [tmpfs](tmpfs.md) | No |
| `/boot` | Read-only startup archive served by tmpfs | Replaced with the boot image |

The [block service](block.md) validates the partition map and exports
only the root extent to the filesystem. Only the driver can submit I/O
to the device. No regular application has a raw disk grant.
[FAT32](fat32.md) has a separate test configuration. The system disk has
no special `/data` mount.

## Walking a path

A [native client](../../user/client/files_path.hpp) selects a service
grant by the leading mount component or the inherited physical directory.
The directory and relative operand remain separate until the client
encodes the request. The owner checks [permissions](identity.md#file-access)
at each step, including before `.` and `..`. For example,
`/home/alice/../bob` requires permission to search Alice's home. A trailing
slash requires a directory.

The [ext2 walk](../../user/services/ext2/namespace.cpp) follows up to
40 symbolic links, relative to the link's parent or the root. The final
component follows the operation's rules. Removing a symlink removes the
link itself. Directory enumeration uses a continuation, so callers can
read a directory larger than one reply. A concurrent edit can change the
sequence. The owner protects mount anchors, the home directory parent,
the private account store and the orphan directory.

A single walk stays within its owner. Cross-owner symlink expansion and
redispatch after a parent component are pending. Use an absolute path
to select a different mount. `cd` saves the physical name returned by
the owner. A later rename can invalidate it. A cross-owner rename fails.
The [copy utility](coreutils.md) can instead hold two independent leases.

## Disk profile

The [image builder](../../scripts/system_disk.py) creates a revision 1
ext2 filesystem with 4 KiB blocks and 256-byte inodes. It enables
`filetype`, `sparse_super` and `large_file`. The [volume reader](../../user/services/ext2/disk.cpp)
also accepts 1 and 2 KiB blocks, 128-byte inodes and full backup
superblocks. It checks supported feature flags, group geometry, metadata
placement, bitmaps, free counts on clean media and the root directory
before admitting changes. It rejects unsupported formats such as journals
and extents. Full allocation and cross-link verification belongs to an
offline checker.

The filesystem stores Unix owners, groups, modes, link counts and times
in standard inodes. Regular files use direct and up to three levels of
indirect pointers. Holes read as zeros. Truncation releases data and
unused pointer blocks. One clean [metadata page](../benchmarks/storage/root.md)
per owner serves repeated sector reads. Single-sector writes update the
corresponding entry. Overlapping block writes invalidate cached sectors.

## Open files and recovery

Opening a file returns a lease and the selected object's identity, size
and permissions in one reply. Later operations authorize the lease
against the [open catalog](../../user/services/ext2/catalog.cpp).
A writable lease may truncate the selected object. An open descriptor
can outlive a rename or deletion. See [open descriptions](descriptors.md)
for offsets shared by the C runtime.

When an open inode would lose its last name, the owner first creates
one private link under `/.orphans`. That link does not count towards
the public link count. The final lease release, including release on
process death, permits the owner to unlink the retained inode. Init
retains the sparse catalog across service replacement. A replacement
checks the volume identity and physical links, rechecks live leases and
reclaims abandoned entries. A cold boot has no surviving application
leases. An ambiguous interrupted edit can prevent attachment.

The first mutation marks the volume dirty and flushes the mark before
changing other blocks. `sync` flushes data and metadata, records the free
totals and clean flag in the primary superblock, then flushes again.
A clean shutdown also requests a checkpoint. A failed write or flush
stops further writes. No journal guarantees atomic recovery from power
loss. Dirty media remain read-only or fail to attach. Local login stays
unavailable on an untrusted root. The recovery console can inspect
`df`, service status and the public archive. It never repairs the disk.

## Check a disk

Stop QEMU before checking the shared image. The host check validates
the GPT and runs a read-only consistency check on an extracted root.

```sh
python3 scripts/system_disk.py .xcore/system.img --check
xmake test ext2-volume/volume ext2-catalog/leases ext2-namespace/paths
XCORE_ACCEL=kvm xmake test -j1 system/root system/identity system/rootio
```

The guest suites use private disks. See the [acceptance record](../plans/root-volume.md)
and [storage measurements](../benchmarks/storage/root.md).
