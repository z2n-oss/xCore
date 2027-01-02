# Volatile files and open objects

The volatile file service provides a writable `/tmp` and the read-only
startup archive at `/boot`. The [client](../../user/client/files_path.hpp)
routes both names directly to this service. [Ext2](ext2.md) owns the rest
of the system namespace. A diskless boot uses the volatile service's
synthetic root at `/`.

After [login](../guide.md#set-up-a-local-account), an administrator
can try the following sequence. Restarting the file service or its
manager preserves successful updates. Rebooting xCore discards the RAM
tree and reads the archive from the new boot image.

```text
xcore> write /tmp/demo first
xcore> append /tmp/demo -second
xcore> svc restart tmpfs
xcore> cat /tmp/demo
first-second
```

## Access checks

For a named operation the service resolves the [subject](subjects.md)
captured at request admission in the read-only session projection.
It needs no synchronous request to the [issuer](identity.md).
Walking a directory requires search permission. Creation and deletion
require write and search on the parent. A sticky directory also checks
the directory and target owners. A set-group directory passes its group
to children and its set-group bit to child directories. Only the owner
can change a mode. Group membership is required to request set-group.
An administrator receives no implicit filesystem bypass.

The synthetic root and archive are read-only. The sticky `/tmp` has
mode `01777`. In a session-enabled boot the [public exception](../../user/services/tmpfs/request.hpp)
permits unassigned or revoked callers to list, inspect and read the
archive, including read-only opens. Such paths must start with `/boot`
and contain no `..` component. A failed login service never enables
anonymous writes. A diskless boot uses one anonymous ID outside the
space of normal accounts and offers no user separation.

The retained records store UID, GID and mode. Reattachment rejects older
formats. Unknown timestamps are zero. A mode change or session revocation
does not cancel previously granted [open descriptions](descriptors.md).

## Ownership and capacity

[Init](../../user/init/init.cpp) retains one exclusive sparse memory
object. Its budget in pages is half of the free memory observed on
creation. This sets a ceiling, without reserving the physical pages.
The manager grants the current service access to the object. Only that
service interprets its contents. The [recovery console](services.md#recovery-console)
can start without it.

Two pages hold the initial superblock and packed records. Further pages
store either more records or individual blocks of file data. A vacant
slot can be reused. An empty slab or obsolete block releases its backing
page. Directory storage grows with the number of children. A directory
reports a byte size of zero to `stat`. File allocation
follows the number of populated blocks. A write at a distant offset
leaves the intervening hole readable as zeros.

The service rebuilds its indexes from page tags and committed records.
Links use mapping-relative offsets. A shared ordered index maintains
subtree counts for the first spare page, inode identity lookup, sorted
directory enumeration and per-file block lookup. Only a single slab
needs a fixed-width vacancy mask. Listing cursors count complete entries
in the current directory order. A concurrent edit can change that order.

## Requests and leases

The [wire records](../../user/protocol/files.hpp) distinguish operations
on names from operations on an open object. Paths are inline, up to 64
bytes including the terminator. The archive supplies its own immutable
index. RAM inode IDs increase across deletion, reuse and service restart.

| Request | Inputs | Success |
| --- | --- | --- |
| Open | A provisional lease handle, access and creation flags, and a path | The listener binds the handle once before exposing a new name or truncating a file. |
| Attributes | Path or bound lease | Type, inode, owner, group, permissions, links, length and allocation |
| Clear | Bound writable lease | Truncate the selected object to zero without looking up its name again. |
| Extent | Bound lease handle | Current logical length in bytes |
| Read or write | Bound handle, byte offset and count | Byte count, plus the effective offset for writes |
| Append | Bound handle and count | The owner chooses the current end and publishes the extension in one operation. |
| Rename | Source and target paths | The source keeps its identity. A replaced open target keeps its old contents. |

Short transfers use the text array as binary storage. Longer transfers
attach a mapping covering the requested byte count. A write grants the
server read access. A read grants read and write access. Only inline bytes
contribute to the message length. Callers keep the submitted buffers
stable until completion.

The listener resolves a client handle with the delivered request token
under [ADR-0018](../adrs/0018-service-leases.md). A detached file leaves
the directory immediately. Its stable identity and blocks remain usable
through open leases. The listener queries only newly detached objects
after a namespace change. It checks the detached list after readiness
and on a coalesced final-release event. One positive query arms a watch.
A failed query conservatively retains the object. Process death and
ordinary handle closure use the same last-reference mechanism.

## Publication and recovery

Each service instance owns one event loop. It stages changed blocks
under a newer revision. A complete replacement advances the oldest
visible revision too. Extending a populated tail can write directly
into the hidden suffix after all fallible allocation has succeeded.
A partial overwrite preserves only the unaffected bytes in the touched
block. Staging can require temporary space even at an unchanged file
length. A budget failure returns `limit`. Failure to obtain physical
memory returns `no_memory`. Both leave the prior contents intact.

Publishing one aligned source offset commits the prepared record and
an optional rename victim. The owner applies the change and clears that
offset before acknowledging the operation. A stopped request can have a
committed effect even when no reply arrived. Do not retry a mutation
based on timeout or disconnection alone.

On attach, enumerate only resident pages and finish any committed edit.
Check IDs, lengths, types, names, parents and reachability. Rebuild the
newest visible revision of each block. Clear the invisible final suffix
before a future extension can reveal it. Discard incomplete and superseded
pages only after validation. A damaged image fails attachment without
being reformatted. The design tolerates termination of the sole writer.
Arbitrary corruption by a holder of its storage capability remains
outside the recovery guarantee.

## Verification

Run `xmake test tmpfs-contracts/publication` for sparse growth, metadata
reuse, interrupted publication, rename, allocation failure and recovery.
The test backend makes unmapped pages inaccessible. The
[native guest probe](../../tests/qemu/tmpcheck.cpp) runs in a test
archive. It checks pagination beyond a byte-sized directory, a binary
transfer crossing several pages, a sparse tail, a short grant and an
unlinked object. The driver can replace the service between filling and
draining the directory.
