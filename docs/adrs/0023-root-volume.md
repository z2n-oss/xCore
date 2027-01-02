# ADR-0023 — Mount an ext2 root through user-space capabilities

- **Decided on** 2027-01-02
- **Supersedes** the default mounts in [ADR-0020](0020-storage.md)

## Context

FAT32 served as the first persistent volume. It has no native Unix owner,
group or mode fields. Accounts, directory search, shared directories and
persistent private homes require those fields. The console must still be
usable when a damaged disk or an unavailable driver prevents a mount.

## Decision

Use one GPT system image with an EFI System Partition, a 16 MiB Microsoft
Reserved Partition and an ext2 root partition. Keep the reserved partition
unused. Firmware reads the ESP. After the handoff a user-space virtio-blk
driver owns the same isolated device and confines filesystem I/O to the
checked partition. Validate the protective MBR, both GPT headers, entry
arrays, checksums, boundaries and non-overlap. Ambiguous, missing or
corrupt maps do not confer raw-disk authority.

Mount ext2 at `/`, a volatile filesystem at `/tmp` and the read-only
startup archive at `/boot`. Remove the fixed `/data` route. Keep the
FAT32 implementation and a separate volume test. An explicit raw-volume
configuration may only be selected by trusted startup policy.

Use a user-space VFS with ordinary Unix file and directory semantics.
A mount couples a namespace location to a service capability. Resolve
names from a root or current directory, retaining search checks at every
step. A client may select a mount it holds. The server enforces its own
root, access and lease rules even for handcrafted requests. Normal reads,
writes and asynchronous completions go directly to the owner. The kernel
does not traverse paths, interpret inodes or route filesystem requests.

Validate the ext2 feature profile before use. Mark the disk dirty before
changes, flush data and metadata before marking it clean and refuse
ordinary writes on a dirty mount. Keep lease identity independent of
names and open offsets. Maintain link counts, sparse data, hard and
symbolic links, and last-reference reclamation across unlink and rename.
Protect retained state against stale inode numbers and service replacement.
Admission to the writable namespace also requires the checks in
[ADR-0024](0024-local-sessions.md).

## Alternatives

A global forwarding VFS process would sit on every high-volume request
and introduce another failure dependency. A synthetic FAT ownership
database would need to follow external moves, long name aliases and
directory slot reuse. Putting account data on the old shared data disk
would expose it to ordinary application capabilities.

## Consequences

The host image builder uses an existing e2fsprogs installation. Use
standard filesystem tools for independent reads and consistency checks.
No journal or automatic repair is promised. Keep the native recovery
console independent of the disk and of login availability. Defer USB
transport, device insertion and separate GPT and MBR removable FAT32
volumes. Follow [the acceptance plan](../plans/root-volume.md).

## References

- [UEFI GUID partition table](https://uefi.org/specs/UEFI/2.11/05_GUID_Partition_Table_Format.html)
- [Reserved partition](https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/configure-uefigpt-based-hard-drive-partitions?view=windows-11)
- [Ext2 on-disk layout](https://docs.kernel.org/filesystems/ext2.html) and [directory records](https://docs.kernel.org/filesystems/ext4/directory.html)
- [mke2fs](https://man7.org/linux/man-pages/man8/mke2fs.8.html)
