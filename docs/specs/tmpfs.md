# Volatile files and open objects

The root filesystem starts with a writable `/tmp` and the read-only
archive at `/boot`. Restarting the file service or its manager preserves
successful updates. Rebooting xCore discards this volume.

```text
xcore> write /tmp/demo first
xcore> append /tmp/demo -second
xcore> svc restart tmpfs
xcore> cat /tmp/demo
first-second
```

## Access checks

Each path operation resolves the subject captured at request admission.
Walking a directory requires search permission. Creation and deletion
require write and search on the parent. A sticky directory also checks
the directory and target owners. A set-group directory passes its group
to children and its set-group bit to child directories. Only the owner
can change a mode. Group membership is required to request set-group.
An administrator receives no implicit filesystem bypass.

The synthetic root and archive are read-only. The sticky `/tmp` has
mode `01777`. With an active session store, unassigned callers can
only read `/boot`. A diskless boot uses an anonymous ID outside the
space of normal accounts. This mode has no user separation. The retained
metadata format now stores UID, GID and mode. Reattach rejects older
formats. Leased I/O keeps its originally granted rights.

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
page. Directory size follows the number of children. File allocation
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
on names from operations on an open object. The existing short path
encoding remains available to the shell. The archive supplies its own
immutable index. RAM inode IDs increase across deletion, reuse and
service restart.

| Request | Inputs | Success |
| --- | --- | --- |
| Open | A provisional lease handle, access and creation flags, and a path | The listener binds the handle once before exposing a new name or truncating a file. |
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
