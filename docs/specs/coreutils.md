# Native Coreutils

Each [command](../../user/coreutils/) is a separate C++26 executable in
`/boot`. It links the native runtime, talks to the service owning each
object and exits with its own status. The tools use no POSIX descriptors,
libc entry point, GNU Coreutils source or resident command service.
They work with the [recovery console](services.md#recovery-console)
before a Unix shell is available.

## Try it

Log in on a [system disk](../guide.md#set-up-a-local-account) first.
A diskless boot has anonymous access to the temporary tree.

```text
xcore> cd /tmp
xcore> run /boot/pwd
/tmp
xcore> write "first note" one
xcore> cp "first note" copy
xcore> append copy -two
xcore> cat copy
one-two
xcore> rm copy
xcore> rm "first note"
```

Use `NAME [ARGS]`, `run NAME [ARGS]` or `bg NAME [ARGS]`. A direct
`/boot/NAME` is also valid. Foreground success returns to the prompt.
A nonzero exit prints `exit=N`. Ctrl+C interrupts the foreground job.
A background launch prints its PID and shares the serial output stream.
The [manager](../../user/supervisor/policy.hpp) controls image selection
and grants. An application cannot inherit the console's management badge.

## Commands

| Invocation | Behavior and limits |
| --- | --- |
| `pwd`, `ls [DIRECTORY]` | Print the inherited physical directory or enumerate the selected directory. A slash marks a directory. |
| `cat FILE ...` | Concatenate files at their opening lengths. The serial display labels ELF files and terminates a final partial text line. Use `cp` for exact binary data. |
| `stat PATH` | Follow the final link and show object number, owner, group, octal mode, link count and length on tmpfs or ext2. |
| `df` | Show the ext2 mount state and free block and inode counts. |
| `mkdir PATH`, `rmdir PATH` | Create one directory or remove one empty directory. |
| `touch FILE` | Create an empty file or leave an existing regular file intact. No explicit timestamp selection. |
| `write FILE TEXT`, `append FILE TEXT` | Replace or append the literal remaining text in one bounded name operation. Neither adds a newline. |
| `cp SOURCE DESTINATION` | Copy a regular file to an exact pathname. Preserve an existing destination's mode. For a new file apply the creation mask to the source permissions. |
| `mv SOURCE DESTINATION`, `rm FILE` | Rename within an owner or remove a name. No recursive removal. |
| `ln TARGET LINK`, `ln -s TARGET LINK`, `readlink LINK` | Create a hard link, store a symbolic target or display that target on ext2. A relative symbolic target belongs to the link's parent. |
| `chmod MODE PATH` | Apply an octal mode through the owner. Set-user-ID is unsupported. |
| `sync [PATH]` | Checkpoint the selected owner. The default is the root mount. |
| `id`, `whoami`, `groups` | Show the active credential, account name or effective group names. Membership reflects the login snapshot. |
| `echo [-n] [WORD ...]` | Print words separated by spaces. The optional flag suppresses the final newline. |
| `true`, `false` | Return exit status zero or one. |

The console retains `cd`, `umask`, interactive authentication, account
edits and job control. It also retains service administration, clock
control, task and kernel diagnostics, fault injection and shutdown.
`echo` as a command runs the ordinary utility. `svc status echo` still
addresses the service whose protected archive image is `echod`.

## Names and bytes

The shell accepts up to 4,095 bytes per command. Double quotes around a
complete operand preserve spaces. Embedded quotes, escape sequences,
variable expansion, redirection and shell pipelines are outside this
grammar. `write` and `append` take their text literally after the path
and its whitespace separator. Missing text fails before any change.
A short inline name leaves 88 bytes for
text. A disk request with mapped names can carry up to 152 bytes of text.
Longer single edits fail without truncation. Copies use page-sized reads
and writes and can cross mounts.

Clients join relative names with the directory at request encoding.
Each [file owner](descriptors.md) checks the walk. The directory snapshot
does not follow a subsequent rename. The current mount selector cannot
continue a walk in a different owner through a symlink or a parent
component. Use a direct absolute path after crossing an anchor. A
same-object copy fails before clearing any data, including through
aliases. A later read or write error can leave a partial destination.
A lease pins the file identity. Other holders can still modify its contents.

## Launch and recovery

The [run request](../../user/protocol/command.hpp) carries a terminated
command and absolute directory. Both strings together fit inline up to
152 bytes. For a larger request the sender retains a temporary object
and grants read access to the manager. The manager copies that payload
once, checks both lengths and prepares the [native entry record](runtime.md).
Only the initial request can convey the grant or consent to launch.
A replacement manager accepts an attachment to the same job ID.
It never starts another copy to recover a missing reply.

Before login, a system disk allows foreground `pwd`, `ls`, `cat`,
`stat`, `df` and `id`. The unassigned subject can only read archive
names under `/boot`, observe mount health and check for an active session.
Each owner independently checks this boundary. Service status and the
account setup prompts remain available even with file services offline.

Run `xmake test system/volume system/root system/storage system/libc`
for the integrated paths. See [command costs](../benchmarks/system/coreutils.md)
for archive growth and measured launch latency.
