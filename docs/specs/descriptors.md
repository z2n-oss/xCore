# Open descriptions and shared positions

At open time the [client](../../user/client/files_path.hpp) selects
[tmpfs](tmpfs.md) for `/tmp` and `/boot` and [ext2](ext2.md) for the
rest of the system namespace. A diskless boot has only the volatile
owner. The server checks the actual path against the [admitted subject](subjects.md)
and its own namespace rules. A local descriptor references an open
description, which holds a service port and a [lease](../adrs/0018-service-leases.md).
Reusing a pathname cannot redirect an open description.

Native and C clients start relative names at the physical directory
inherited from the launcher. The client borrows the directory and the
operand until request encoding. It preserves search checks on every
non-root component, including those preceding `..`. A name snapshot
cannot follow a directory rename. Cross-owner path continuation still
needs a VFS protocol.

The lease preserves authorized I/O after logout, a mode change,
unlink or replacement. New lookups still need current authorization.
The last close or process death permits reclamation of an unlinked
object. Tmpfs retains the detached contents in RAM. Ext2 protects
the last unlinked inode with a private link until its leases expire.
That link does not count toward the public link count.

## Native file protocol

Creation carries a separate mode-present bit so that mode zero survives
transport. Servers validate all flags before interpreting the mode.
[Extended metadata](../../user/protocol/files.hpp) includes inode number,
file type, permissions, links, UID, GID, timestamps, block size, byte
length and allocated 512-byte units. A name query may follow or inspect
the final symbolic link. An open query uses the existing lease. A compact
native query returns just the directory flag and size.

A successful open returns an owner-local object number, size and low
permission bits in the same reply. The size and permissions are a snapshot,
including creation or truncation. Use a lease query for current values.
Only the lease authorizes I/O. FAT32 derives a copy mode from its read-only
attribute. Its object number is comparable while both opens are live.

The native [copy tool](../../user/coreutils/files/cp.cpp) opens both files
before truncating the destination. It compares their service ports and
object numbers while both leases are live. This catches two names for
the same object. On all three owners, `FileOp::clear` truncates through
the writable destination lease so a concurrent rename cannot redirect
that operation. A failed copy can leave a partial destination.

## C interface

The [file calls](../../libc/src/io/files.cpp) cover `open`, `creat`, `close`,
`read`, `write`, `pread`, `pwrite`, `lseek`, `fsync`, `unlink`, `remove`,
`rename`, `link`, `symlink` and `readlink`. Use `isatty`, `dup`, `dup2` and
`fcntl` with `F_GETFD`, `F_SETFD`, `F_GETFL` and `F_SETFL`.
The [flags](../../libc/include/fcntl.h)
cover access mode, creation, exclusive creation, truncation, append and
close-on-exec. Exec remains a separate gate.

Use `stat`, `lstat` and `fstat` for extended attributes. The mount slot
identifies the device in `st_dev`. File creation and `mkdir` accept
permission bits through `0777`. The process-wide `umask` defaults to
`0022`. The shell passes its current mask to launched programs.
Threads share the value. Fork takes a private snapshot.
The file service checks `chmod` against the owner and the actual object
type. It accepts sticky and set-group directory bits. `rmdir` removes
only an empty directory. Ext2 supports hard links and symbolic links.
Tmpfs supports neither and returns zero for unknown timestamps. The
anonymous terminal reports a character device with no numeric owner.
A rename or hard link between different filesystem services fails with
`EXDEV`. The opening service must be present.
Replacing a server interrupts pending calls. The application can use its
live description again after the service reattaches the same object.

## Native transfers

The [binary codec](../../user/client/file_io.hpp) accepts a lease,
operation, offset and byte range. A short transfer fits in one message.
Larger transfers lend a region with the permissions required by the
operation. Keep the lease and caller buffer alive through completion.
Append is one server operation. Its result includes the chosen offset.
A successful read copies only the bytes reported by the server after
checking bounds and payload length.

Use the same codec in an exclusive call, an explicit event loop or
[transfer_async](../../user/client/async.hpp). The coroutine keeps its
mapping and grant through the terminal event. A timeout can interrupt
the wait after the service committed a write. Do not replay it blindly.
An interrupted sequential operation can therefore leave the previous
position visible even when the file changed.

## Descriptor lifetime

The [libc table](../../libc/src/io/table.cpp) stores local flags and
references in a sparse radix index. A branch records occupancy and
full children. Allocation picks the lowest free number. Empty nodes
return to the allocator. Opening reserves a number and storage before
the server can create or truncate a file. An unsuccessful open drops
the private lease and reservation.

`dup` and `dup2` share an open description. Independent opens have
separate positions. A short table lock protects references and
publication. An operation borrows one reference before leaving that
lock. Closing or replacing a slot during the operation cannot take the
underlying lease away. No table lock spans a service request.
Sequential I/O and seek serialize on the description. Positional calls
leave its cursor untouched and use the explicit offset even if
`O_APPEND` is set. `fsync` asks the original service to synchronize its
volume. An ext2 sync checks the current subject or a trusted service
grant separately. Volatile files remain volatile.

## Fork and page retirement

Only position and status flags need shared mutable storage. Each
[page](../../libc/src/io/cursors.hpp) contains 256 records. Its vacancy
bits, links and live count are private. A successful fork advances the
allocation generation on both sides. Old records stay usable, but
neither side allocates a newly opened description into an inherited
page. Closing the last local record drops that mapping. The kernel
releases the page once the last process drops its mapping or dies.

This costs unused space in partly occupied inherited pages. Repeated
forks retaining one new file per generation can keep one page per such
generation. It removes the need for a shared reference count that
survives client crashes. Terminal flags and unread bytes move from
static storage to one shared page on the first successful fork.

The runtime locks callbacks, linked resources and the heap in that
order. A pending descriptor borrow, path operation or reservation
returns `Status::busy` from the snapshot. The child gets a private copy
of descriptor flags such as `FD_CLOEXEC`. Applications still coordinate
their own state when other threads can run during native fork.

## Interrupted ownership

[SharedMutex](../../include/xc/shared_mutex.hpp) supports one owner word
per thread in a writable shared mapping. Keep the mapping writable and
live until unlock. The word stores the full thread identity and a
waiter flag. The flag lies in the low half so the ordinary 32-bit
address wait cannot park against an uncontended replacement.

The thread publishes the address in unused submission header space
before acquiring. An ordinary unlock clears the word, wakes a waiter
when required and disarms the address last. A thread cannot nest this
operation or fork while armed. On exit, the kernel checks alignment,
mapping authority and the existing shared frame. It clears only a
matching owner and wakes the registered prefix even if death happened
between unlock and wake. No new page or waiter is allocated for exit.

This releases ownership without repairing an arbitrary interrupted
transaction. The cursor publishes its nonnegative offset and append
flag in one aligned word so either visible value is valid.

## Checks

Run `xmake test descriptor-contracts/descriptors local-contracts/local`
for index growth, allocation failure, page retirement, malformed
responses and concurrent owner release. Use
`XCORE_ACCEL=kvm xmake test system/libc system/mixed` for real fork,
parallel I/O, fault recovery, missing services, coroutine deadlines
and resource return. `system/root` covers session revocation, retained
lease access and process death on a private GPT disk. The separate
`system/storage` fixture runs `fdtest data` against a disposable
[FAT32 root](fat32.md). It verifies a multi-page transfer, cross-mount
rejection and both open descriptions after replacement and unlink.
