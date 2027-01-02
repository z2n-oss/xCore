# FAT32 test volumes

The [system disk](../adrs/0023-root-volume.md) boots from a FAT32 EFI
System Partition and mounts [ext2](ext2.md) at `/`. Firmware reads the
ESP. The FAT32 service described here runs only in a private guest
fixture. USB storage and removable media are [future work](../plans/root-volume.md).

The [test archive](../../tests/qemu/fixtures.hpp) replaces the ext2
owner with `fat32`, removes `identity` and selects `raw` on the
[block driver](block.md#volume-selection). It boots from separate
read-only media. The disposable disk supplies the entire root volume.
The service uses file leases and access flags. FAT32 has no Unix owner,
group or mode fields and this fixture has no login or private account
store. Only the volume service receives the block grant.

## Create an empty volume

`XCORE_ACCEL=kvm xmake test system/storage` prepares its own disk.
To create a separate image for offline experiments, run

```sh
python3 scripts/mkdata.py data.img
```

The [formatter](../../scripts/mkdata.py) creates a sparse 64 MiB file
with 512-byte sectors, one sector per cluster, two mirrored allocation
tables, backup boot records and a root directory. The boot sector is at
offset zero. There is no partition table. Creation fails if the destination
already exists, including a symbolic link. Keep a copy before experimenting
with a populated image.

The transport test alone uses `--blocktest`. It adds 32 scratch sectors
and a marker sector beyond the volume's declared end. The filesystem
uses the sector count in the boot record even on a larger device.

## Names and contents

The [volume interface](../../user/services/fat32/volume.hpp) takes absolute
paths. The fixture creates an ordinary directory named `/data` on this
volume. A request for `/data/logs` reaches the root owner with both
components intact. The [client](../../user/client/files_path.hpp) routes
`/tmp` and `/boot` to [tmpfs](tmpfs.md). Rename stays within one mount.
Short paths travel inline. The client can attach up to two paths for
rename, each at most 4,096 bytes including the terminator.
The receiver copies both names before validation. A long listing result
can reuse the caller's writable attachment after that copy.

- The engine accepts UTF-8 and stores up to 255 UTF-16 code units per
  component. It preserves spelling, folds ASCII case and compares other
  Unicode scalars exactly. The shell can impose a shorter input limit.
  Empty components, `.`, `..`, trailing spaces or periods, control characters
  and reserved FAT punctuation are invalid.
- Long names include a checked 8.3 alias. A broken long entry falls back to
  its short name. Use ASCII for legacy short names. OEM code-page conversion
  and Unicode normalization are outside this profile.
- Each file can hold up to 4 GiB minus one byte, subject to available
  clusters. A write beyond the end fills the gap with zeros and consumes
  real storage. Replace can shorten a chain. Append uses the current size.
  Rename can replace a file or an empty directory of the same kind.
- A listing uses a logical cursor and returns one complete name per entry.
  A cursor is valid for the current directory contents. A directory slot
  can be reused after deletion. The [lease contract](../adrs/0018-service-leases.md)
  separates service identity from this on-disk location.

## Open files and replacement

The [service](../../user/services/fat32/fat32.cpp) drains published
events before starting an exclusive block request. Each operation has a
finite deadline shared by its sector requests. The caller keeps its
request buffer alive until completion. Only the volume owner talks to
the block driver.

The [open catalog](../../user/services/fat32/catalog.hpp) lives in one
exclusive sparse region retained by init. An independent open obtains a
fresh 64-bit lease key and a reference to a separate file identity.
Duplicated descriptors share their original grant. An unbound handle,
a grant left inactive after a failed mutation and a grant lacking the
requested access cannot read or modify a file. The serving process checks
the delivered request against the live caller on every handle operation.

Long and short names resolve to the same object. Rename updates the
object's directory locator. On unlink or replacement, an open victim
moves into `/XC$OPEN` until its last lease disappears. No data
chain needs copying. Replacement preflights the private entry before
changing either public name. This reserved directory has an exact
uppercase 8.3 name. Clients cannot traverse it through case variants,
create names under it or see it in root listings. Its hidden attribute
is a courtesy for external readers. A preexisting directory is never
adopted. If the reserved name is occupied after a cold reboot, preserve
the disk for offline inspection. Detaching more open files can then
return a conflict.

One live file records its last verified cluster and index. A later
forward operation can resume from that position. The service still checks
the directory locator and verifies the remaining links before a write.
Cutting a chain or releasing space invalidates all saved positions on
that volume. An I/O failure disables reuse. A replacement service never
trusts retained positions. See the [traversal study](../benchmarks/storage/README.md)
for sequential, mixed, fragmented and reverse reads.

On restart the service walks resident catalog pages, rebuilds the
identity and directory indexes, and queries the live grants. A positive
query arms the next final-close event. Empty record pages are returned
to the system. The block binding and retained region belong to one
mount. Changing disks under a live mount is unsupported. A different
volume serial fails reattachment, while an equal serial alone cannot
establish identity.

An interrupted edit may have reached the media. The owner marks affected
open objects interrupted before changing disk records. It restores their
bindings after success or a known preflight failure. If an object's
binding remains uncertain, the old handle reports interruption. The
service never guesses from a reused name or slot. Query the namespace
before deciding how to recover from a timeout or disconnection.

## Durability and recovery

A single owner edits the volume. The transport completes a bounded sector
request before the owner reuses its buffer. The engine batches contiguous
data transfers up to one page and applies changes to allocation links by
FAT sector. It preserves the reserved upper bits of each link.

1. Mount validates geometry, backup records, mirror agreement and the root
   chain. It counts free clusters directly and treats FSInfo as a hint.
   The supported profile uses two mirrored FATs, 512-byte sectors and
   power-of-two cluster sizes up to 32 KiB.
2. Before the first edit after a clean checkpoint, both copies of the
   shutdown marker are marked dirty and flushed.
3. An explicit sync writes the free count and next-free hint, flushes
   data and metadata, then publishes and flushes the clean marker.
   Wait for sync to complete before detaching the device.
4. An I/O failure stops further edits. A dirty volume or a volume with
   a recorded device error mounts read-only if the structures still pass
   validation. Conflicting allocation links or malformed geometry prevent
   the mount. Save the image and check it offline before attempting repair.

A failed checkpoint leaves durability uncertain. A crash during rename
may leave both directory records visible. FAT32 provides no transaction
log here. A successful mount does not prove that every file is intact.

## Verification and references

Run `xmake test fat32-contracts/volume` for the [host checks](../../tests/host/fat32.cpp).
They exercise directory growth, names split across entries, sparse offsets,
replacement, cluster reuse, lease recovery, an orphaned long name with
the checksum of a later short record, malformed volumes and failures
at every write and flush of a sample creation and replacement.

The [guest fixture](../../tests/qemu/storage.hpp) creates a private disk
and keeps the original image untouched. It checks names and contents,
service replacement with a live detached file, explicit sync, graceful
shutdown, abrupt power loss and read-only recovery. On failure it leaves
both images beside the serial transcripts. On a host with 7-Zip,
`7z t -tFAT data.img` can independently read a closed volume.

The on-disk structures and long-name rules follow the
[Microsoft FAT Specification, sections 3–7](https://jyywiki.cn/pages/OS/manuals/MSFAT-spec.pdf).
The [Microsoft FAT32 File System Specification 1.03](https://www.pcjs.org/documents/papers/microsoft/MS_FAT_OVERVIEW_103-2000-12-06.pdf)
also describes the 65,536-entry directory limit. A long name consumes
multiple 32-byte entries.
