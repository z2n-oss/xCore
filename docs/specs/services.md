# Service lifecycle

The first user process, [init](../../user/init/init.cpp), holds root
authority and starts a [service manager](../../user/supervisor/manager.cpp).
The manager supervises device drivers, filesystem owners, the identity
service, the echo server and the shell. It also runs finite jobs. Try
these commands as an administrator at the
[serial prompt](../guide.md).

```text
xcore> svc
xcore> svc status boot-check
xcore> svc start sample
xcore> svc status sample
xcore> svc stop sample
xcore> svc restart tmpfs
```

`ps` lists live processes. `svc` keeps the history of each definition
across instances. A stopped service has PID 0. The row reports its most
recent outcome, the number of launches, restarts, failures and forced stops.
A crash records the exception vector. A pending timer reports the remaining
guest milliseconds.

## Recovery console

Every valid service graph starts `serial` independently and starts `shell`
after `serial` alone. Both must have `autostart = yes`. The prompt can appear
while other services are starting. The default `boot-check` job probes tmpfs
and echo once both report ready. Its result is visible through `svc`.

A console-only manifest can omit tmpfs and echo. To keep them available for
manual start, set `autostart = no` on both services and on `boot-check`.
An active job would otherwise activate its inactive prerequisites. Every
declared unit still needs a valid image in the archive. Init reserves stable
ports so the running shell can use a service as soon as it becomes ready.

On a system disk the default storage chain starts `block`, then `ext2`,
then `identity`. The console waits for none of them. Check
`svc status block`, `svc status ext2` and `svc status identity` to locate
a failure. If the ext2 owner is running, `df` reports its flags and free
counts. A writable volume alone does not grant access to its files.

With no assigned disk, the manager skips this chain and tmpfs supplies
a synthetic root with anonymous access. With an assigned disk, a failed
mount or login service never selects anonymous access. The operator can
still inspect service state and read public archive files under `/boot`
when tmpfs is available. A dirty disk can mount read-only or fail
validation. A missing or damaged account record prevents login and
enrollment. Stop the guest before [checking the disk](block.md#volume-selection).

### Local login

The [identity service](identity.md) manages a single serial login.
Check `accounts` and use `enroll USER` only on a fresh volume with its
explicit marker. On later boots use `login USER`. The trusted console
collects the password at hidden prompts. If an account operation loses
its reply, check `accounts` and `id` before taking further action.
Saving an account can succeed even if activating its session fails.

The issuer publishes a [credential snapshot](subjects.md#session-projection)
before installing the subject in the consenting shell. Applications
inherit that subject on launch. Logout revokes future access through
the snapshot, including for children. A running shell retains its session
across issuer and manager replacement. If the shell dies, the issuer
checks its last-release notification and revokes the stale session.
An issuer outage delays that cleanup until replacement. Existing file
leases keep their granted rights.

## Writing a manifest

Edit [boot/services.conf](../../boot/services.conf) and run `xmake`. A
change to that file rebuilds the records, boot archive and both images.
It leaves the kernel and supervisor binaries unchanged. Definitions are
immutable for the duration of a boot. The grammar is a small line-oriented
subset of INI. Each section names one unit. Blank lines and whole-line
comments beginning with `#` are ignored. Values are literal text. A unit
name can use up to 23 bytes.

To limit the number of ordinary applications tracked by the manager, put
`max_applications = 128` (or another unsigned 32-bit value) before the
first section. Zero, the default, leaves admission to available resources.
The quota includes foreground jobs, background processes and forked
children. It excludes service instances and their scheduled jobs so a
full quota cannot prevent a recovery restart. It does not reserve memory.

```ini
[sample]
image = probe
type = periodic
after = tmpfs echo
autostart = no
period_ms = 250
restart = on-failure
```

| Key | Default | Meaning |
| --- | --- | --- |
| `image` | Required | Executable name in the boot archive, up to 31 bytes |
| `args` | Empty | Literal argument string, up to 71 bytes |
| `type` | `service` | `service`, `oneshot` or `periodic` |
| `after` | Empty | Space-separated prerequisite names |
| `autostart` | `yes` | Activate at boot. Use `no` for a manual unit. |
| `timeout_ms` | 3000 | Time to report ready for a service, or to finish a job |
| `stop_ms` | 250 | Grace interval before a forced stop |
| `period_ms` | Required for periodic jobs | Delay from successful exit to the next activation |
| `restart` | `never` | `never`, `on-failure` or, for services, `always` |
| `backoff_ms` | 25 | Minimum retry delay |
| `burst` | 3 | Allowed retries per rolling window, between 1 and 8 |
| `window_ms` | 5000 | Length of the rolling retry window |

Time is monotonic. All durations are unsigned 32-bit milliseconds. The timeout,
grace interval, periodic interval, initial delay and retry window must
be positive. Values below one scheduling quantum are valid. The host
[compiler](../../tools/manifest.hpp)
checks names, policy fields, missing dependencies and cycles.

## Compiled service graph

The boot archive contains `services.bin`. Many units may use one ordinary
program. The number of definitions is independent of the number of archive
entries. The compiler writes XCSU version 2 in little-endian order.

| Part | Layout |
| --- | --- |
| Header | 20 bytes. The four-byte magic `XCSU` precedes the 16-bit version and record size, then 32-bit unit count, edge count and application quota. |
| Definitions | One 160-byte record per declaration. The zero-based declaration index identifies the unit. Each record stores its topological rank and the exclusive end of its dependency list. |
| Dependencies | Sorted 32-bit prerequisite IDs per unit. The first list starts at zero. Each subsequent list starts where the previous one ends. |
| Topological order | One 32-bit unit ID per rank. The compiler chooses the earliest declaration among eligible units at each step. |
| Name index | One 32-bit unit ID per name, in increasing byte order. |

The [decoder](../../include/xc/units.hpp) checks the exact length, strings,
IDs, both permutations and the role policy. Every dependency must point to
an earlier rank. A manifest declares `ext2` and `identity` together.
Only one disk owner can occupy the root port. Either owner requires
`block`. Only the [private FAT32 configuration](fat32.md) selects the
driver's `raw` argument.

The manager borrows the validated archive for its lifetime and
allocates state, reverse edges and a deadline index for the actual graph.
If it cannot allocate this state, startup stops before any service launches.
A later process launch reserves one tracking record before asking the
kernel to start the child. If a fork notification arrives without quota
or memory for the new record, the manager asks the kernel to stop that child.

## How an instance runs

| State | Transition |
| --- | --- |
| `inactive` | A boot or manual request activates the unit and its inactive prerequisites. |
| `waiting` | Wait for every named service to report ready and every named one-shot to exit with code zero. |
| `starting` | Launch a service with a private lifecycle grant. Reject late, duplicate or stale readiness messages. |
| `running` | Publish a ready service's port. For a job, wait for its process to exit. |
| `complete` | A one-shot succeeded. Further starts can run it again. |
| `scheduled` | A periodic job finished. Its next invocation becomes eligible after the delay. |
| `stopping` | Close admission, notify the process and wait for its exit. Force termination after the grace period. |
| `backoff` | Wait for a retry deadline before checking prerequisites again. |
| `failed` | Leave the last error available to the operator. A manual start resets the retry budget. |

Starting a prerequisite does not release a dependent until the readiness
condition holds. A periodic job cannot be a prerequisite. Once running, a
client survives prerequisite loss. It can observe `peer_closed` and choose
when to submit fresh work. Only a new activation rechecks the dependencies.
An unmet condition is visible as `waiting_for`. A periodic job never overlaps
an earlier instance. Long jobs do not accumulate missed runs.

The manager owns all policy transitions in one
event loop. It blocks until an event or the earliest pending deadline.
Independent services can start in parallel. Each change to a readiness
condition updates only direct dependents. A tree of minimum deadlines
lets the manager check for pending work in constant time and select the first
eligible unit in topological order in logarithmic time. During shutdown,
a single cursor walks the same order backwards.

A service calls
`announce_ready()` after initialization and handles `stopping(event)` in
its event loop. The manager checks the source PID, badge and startup deadline.
It acknowledges the service before opening the port. Only successful
publication can release waiting dependents. A failed handshake retains
the original startup deadline. The [serial service](../../user/services/serial/serial.cpp) shows how to
combine this with interrupt delivery. Resource cleanup runs through normal
C++ returns on a cooperative stop. A job can finish with a normal exit code.

## Failure and shutdown

Exits before readiness, faults, nonzero exit codes, launch errors and timeouts
are failures. Each automatic retry doubles the delay for every prior retry
still in the window. A readiness event does not clear that history. After
the limit, an ordinary service enters `failed`. The serial service and
shell wait one full window before trying again. This preserves access to the
only operator console. Use `svc restart` to replace them manually. A direct
`svc stop` for either is denied. The framework does not monitor a running
service's progress after readiness.

A manual stop overrides automatic restart policy. An explicit restart waits
for the old PID's exit before launching its replacement. Control requests
can wait for a result for up to 15 seconds. Timing out a control request
leaves the supervisor's work intact. The shell waits for a new PID and a
readiness event after a crash. It does not poll the failed service.

On `shutdown`, the manager closes application work, requests service stops
in reverse topological order and waits for process exit events before asking
init to power down. This lets the issuer stop before the volume owner
collects leases and checkpoints a writable volume, with the driver still
running. A forced stop may interrupt that work. Use `sync` to check
durability explicitly. An invalid XCBP handoff or loss of init stops the
system. Invalid service records make the manager exit. Init retries
with backoff. A permanently invalid manifest needs a new boot archive.

## Replacing the manager

Run `ps`, then `crash manager`, then `ps` again. Only the manager's
PID changes. Clients still hold the same ports. Serial keeps its device
leases and tmpfs keeps its mapping. No business request passes through
init. A replacement manager loads the same manifest before publishing
the control port.

Recovery uses two kinds of records.

- The kernel posts an ordered birth and exit to init for every child.
  The [ledger](../../user/init/ledger.hpp) holds identities and unacknowledged
  changes. A construction label belongs to the manager. Init treats it as
  opaque. A replacement enumerates existing PIDs, then drains pending
  forks and deaths. A child that died during downtime remains discoverable
  until the exit takes effect.
- Only the manager interprets the [checkpoint](../../user/supervisor/recovery.hpp).
  It deposits a shared memory capability with init. A single writer
  stages changed service rows and commits them together with a release
  store. Each row has two copies. A replacement discards incomplete
  revisions and rebuilds timers, process indexes and dependency counts.
  It matches launches to committed PIDs, finishes interrupted publication
  and honors stop intent, retry windows and shutdown.

During normal operation init fills one page with ordered changes and
signals the manager. The manager advances a cursor after each effect and
signals init when done. Notifications can coalesce. A partial page can
be delivered again from the acknowledged prefix. Replaying an exit
checks the exact PID. The page bounds a transfer, not the ledger.

Reply tokens expire with the receiver. An unanswered administrative
operation reports `management interrupted, query status`. Inspect `ps` or
`svc status NAME` before deciding what to do. A start, stop or kill may
already have taken effect. The shell never repeats such a command on its
own. The foreground job has a separate [reattachment rule](#foreground-applications).
Recovery assumes a trusted manager that may stop at any instruction.
It does not repair arbitrary corruption of the shared checkpoint.

## File requests

The [client](../../user/client/files_path.hpp) selects the volatile port
for `/tmp` and `/boot` and the root port for other paths on a system
disk. Each service checks its own namespace, the admitted subject and
permissions. The owners read a shared credential projection locally.
Only the disk owner receives a [block grant](block.md). Neither the
manager nor the issuer forwards ordinary I/O.

The [file protocol](../../user/protocol/files.hpp) uses one message per
request and reply, with an optional memory grant. A directory query
starts with cursor zero. Tmpfs packs complete rows into the reply.
The disk owner returns one name at a time and can use a writable
attachment for a long result. A zero continuation cursor ends the scan.
The client checks lengths, names and cursor progress. Each reply sees
one committed state. A multi-page scan can see edits between calls.

An [open description](descriptors.md) retains a lease independently
of the path. A write, append or removal in [tmpfs](tmpfs.md) has one
publication point. An interrupted [ext2](ext2.md) edit may require
offline inspection. Neither server can guarantee that a lost reply
means the operation failed. The shell can request termination of the
exact block instance through the management protocol. A stale PID
cannot terminate its replacement.

## Civil time

The [RTC service](../../user/services/rtc/rtc.cpp) reads the q35 clock
in UTC. The shell starts independently. Before the first valid sample,
`clock` reports that time is unavailable. Use `clock sync` to try again.
`clock set SECONDS` changes software UTC until the next successful sample
or reboot. It leaves the hardware and pending monotonic waits alone.

Init owns the stable port, device reservation and one shared page.
The manager gives the driver the I/O lease and write access. Only the
shell receives the control handle. Applications map the page read-only
on first use. One atomic word combines a signed offset with a reserved
unpublished value. Readers add current uptime locally. Failed samples,
driver replacement and manager recovery preserve the last valid offset.

## Terminal input

The serial service owns one pending control reader. An input reply ends
at CR or LF, or at the message boundary for a longer line. The driver
removes ordinary bytes only after an accepted reply. An interrupt watch
consumes one Ctrl+C and leaves ordinary input queued. A replacement reader
displaces the old token. A rejected watch discards its stale interrupt.

Only the control reader can request input. Ordinary applications can
write output. For a hidden line the driver installs a temporary writable
mapping before emitting the prompt. Completion carries no password bytes.
The console lends the resulting page read-only to the issuer and wipes
it when the exchange ends. If the terminal disconnects during entry,
the console discards a hidden line before returning to normal input.

The receive FIFO holds 1,024 bytes. While watching a foreground command,
the driver continues to look for Ctrl+C at capacity. If bytes are lost,
it reports the overflow after the retained prefix. The shell clears its
partial line and the driver skips the damaged suffix up to a line break
or an interrupt.

## Foreground applications

[Native utilities](coreutils.md) are ordinary archive programs. The
command and directory share one bounded payload. A long request lends a
read-only memory grant to the manager. The caller never attaches that
grant to a retry, interrupt or readiness query. The shell retains
`cd`, `umask`, login and privileged controls. The service name `echo`
appears in `svc` and `ps`. Its protected image is `echod`, distinct from
the ordinary application `echo`. The [role table](../../include/xc/boot/roles.hpp)
binds trusted unit names to their specific images.

Each shell numbers its foreground launches from one. The manager binds the number
to the active shell PID, subject, application PID and original run token.
An interrupt requires that shell's management grant and matching subject.
Background launches and forked descendants have independent lifetimes.
A replacement shell starts a new sequence. The manager stops the old
foreground process and retains the PID until the exit receipt arrives.
During this interval a replacement shell can use the console. A new
foreground launch returns `busy` until the slot clears. At most one PID
can match an uncommitted foreground launch during a census. A replacement manager
recovers the job or its terminal result. The same shell posts a fresh
`attach` request with the original JobId. A lost request that never
started a job completes with cancellation. No reattachment starts a
process.

After five seconds without a management connection the shell returns
to the prompt and keeps the unresolved JobId. Use `fg` to attach to
that exact job, including its saved exit result if it finished during
the outage. A new foreground command is refused until this succeeds or
the manager confirms there is no matching job. The background launch
path remains independent. Only the same shell, subject and job
can replace a previous reply subscription.

The shell waits for both exit and Ctrl+C on one event loop. A normal exit
withdraws the input watch. An interrupt asks the manager to stop that exact job.
The run reply reports the exit, including a fault if one occurred first.
The shell drains both tickets before printing another prompt. If serial
disconnects, the shell waits for readiness through the manager and reinstalls
the watch. A failed recovery requests a stop for the foreground job.
An identical readiness subscription from this shell replaces its old
reply token without extending the deadline. A different query or command
on the occupied unit returns `busy`. This lets the console continue even
if the foreground exit withdrew a pending readiness ticket. Target
failure reports `service unavailable`. Losing the management channel
reports a separate interruption.

## Authority

Only the active shell has a management badge. An ordinary service can report
its own readiness. Applications cannot request management operations.
The [trusted user policy](../../user/supervisor/policy.hpp) grants access
to device ranges, interrupts and endpoints. The inline grant array in
the [launch ABI](../../include/xc/abi.hpp) bounds one construction
transaction. A process can grow its handle table independently.

Init retains separate backing objects for tmpfs, the live disk lease
catalog and the public session projection across service and manager
restarts. The identity service publishes snapshots and holds the
private `Badge::accounts` grant to the root owner. This grant confines
account file updates and home provisioning to dedicated operations.
Ordinary clients get a read-only projection and no account maintenance
badge. The manager uses `launch_issuer` to delegate `issue_subject` when
launching the issuer. The manager cannot install a subject itself.

If init cannot create a backing object, the console can still start.
A new manager launch retries acquisition. A service missing a required
object follows its launch failure policy. The trusted policy binds each
bootstrap role to a specific image, including `echod` for the `echo`
service. General services can use the standard client endpoints.
The [listener table](../../user/protocol/startup.hpp) binds each public
service role to one port. Both launch policy and recovery commands consult
it. Replacing the server preserves those client handles. Adding a new
hardware role requires changing the trusted policy.

The manager has construction, reserve and management rights and can bind
existing ports. It cannot delegate system authority, allocate hardware
or power off the machine directly. A transfer-only device grant allows
issuing a use lease to a driver. It does not enable device access.
See [device authority](../adrs/0009-device-authority.md),
[supervision](../adrs/0010-supervision.md) and
[root recovery](../adrs/0012-root-recovery.md).
