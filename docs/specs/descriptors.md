# Open descriptions and shared positions

A name selects a service and a file at open time. Later I/O uses the
same service port and a [lease](../adrs/0018-service-leases.md). Reusing
a pathname cannot redirect a descriptor. A last close or process death
allows the service to retire an [unlinked object](tmpfs.md).

## Native file protocol

Creation carries a separate mode-present bit so that mode zero survives
transport. Servers validate all flags before interpreting the mode.
[Extended metadata](../../user/protocol/files.hpp) includes file type,
permissions, links, UID, GID, timestamps, byte length and allocated
512-byte units. A name query may follow or inspect the final symbolic
link. An open query uses the existing lease. A compact native query
continues to return just the type and size needed by the console.

## C interface

The [file calls](../../libc/src/io/files.cpp) cover `open`, `close`,
`read`, `write`, `pread`, `pwrite`, `lseek`, `fsync`, `unlink`, `remove`
and `rename`. Use `isatty`, `dup`, `dup2` and `fcntl` with `F_GETFD`,
`F_SETFD`, `F_GETFL` and `F_SETFL`. The [flags](../../libc/include/fcntl.h)
cover access mode, creation, exclusive creation, truncation, append and
close-on-exec. Exec remains a separate gate.

The starting directory is the root. Use `stat`, `lstat` and `fstat`
for extended attributes. File creation and `mkdir` accept permission
bits through `0777`. The process-wide `umask` starts at `0022`,
is shared between threads and follows the private snapshot across fork.
The file service checks `chmod` against the owner and the actual object
type. It accepts sticky and set-group directory bits. `rmdir` removes
only an empty directory. A server may reject unsupported operations
such as hard links on tmpfs. Unknown tmpfs timestamps are zero.
The anonymous terminal reports a character device with no numeric owner. A rename across
mounts fails with `EXDEV`. The opening service must be present.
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
volume. Volatile files remain volatile.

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
and resource return. `system/storage` also runs `fdtest data` against
a disposable volume. It verifies a multi-page transfer, cross-mount
rejection and both open descriptions after replacement and unlink.
