# ADR-0025 — Launch native utilities independently of the shell

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

The recovery shell has accumulated file tools, session queries and
diagnostics. A replacement shell needs the same operations and should be
able to invoke the same applications. Native C++ programs can already
talk directly to the file owners using grants and leases.

## Decision

Build each utility as a separate C++26 ELF executable in the startup
archive. Use one target per command, direct native clients and small
shared parsing helpers. Keep the utility sources independent of libc,
GNU Coreutils, Bash and the shell. Use normal foreground and background
launch, delegated identity, interruption and completion. Keep raw image
selection and grant assignment in the user-space manager.

Pass an immutable argument and working-directory snapshot at launch.
A short request fits in one IPC message. A longer one can borrow a
bounded, read-only memory grant. The manager snapshots the request,
validates the lengths and supplies only the actual bytes to the new
process. Kernel construction knows only the size of an opaque context.
A pathname can select an object only through the process's grants and
the owner's checked walk. Changing the shell's path later cannot affect
a running program.

Keep commands that change shell state or require its private grants
in the recovery console. These include session transitions, directory
changes, the creation mask, foreground ownership and service controls.
Recovery may start a small set of read-only tools before login. The
tools run as ordinary applications. Their file owners independently
enforce the unassigned subject and the public archive boundary.

## Consequences

Each command pays a process launch and has an independent failure
boundary. Record archive size and end-to-end command cost. Share code
through native source libraries and link only used sections. Defer a
shared utility runtime until measurements justify its recovery and
startup dependencies. A process starts with a physical directory name.
A directory lease that survives rename or unlink remains a later VFS
requirement for POSIX working directories.

Finish the [native utilities](../plans/users-and-shell.md) before
resuming the [upstream Bash port](0022-applications.md). Keep the
existing upstream probe results and the independent recovery shell.
