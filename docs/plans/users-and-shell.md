# Users, sessions and Unix applications

The [credential decision](../adrs/0021-credentials.md) and
[application decision](../adrs/0022-applications.md) define two parallel
tracks. Keep the [native recovery console](../guide.md) available through
both. The long-term target is a full interactive GNU Bash session with
Readline and a useful command set on a multi-user machine.

[The root-volume gates](root-volume.md) bring M2, M3 and local password
verification from M4 forward. The first persistent root uses ext2.
FAT32 stays available for independent tests and future removable media.

## Current system

The [root volume](../specs/ext2.md) now stores [local accounts](../specs/identity.md),
private homes and ordinary files. The serial shell authenticates one
interactive session. Independent programs inherit its protected subject,
creation mask and physical directory. Client grants select the namespace.
The [native commands](../specs/coreutils.md) are available on both boot
images. A diskless console keeps the temporary and archive routes.
[Native libc](libc.md) supplies file metadata, descriptors, streams,
pthreads and reentrant account lookups. The remaining POSIX work
includes true working-directory references, directory streams, process
replacement, signals and terminal groups.

## Identity and isolation

- [x] **M1. Provenance.** Define the issuer grant, immutable revision,
  unassigned state and request-bound query. Check inheritance at direct
  launch, delegated launch and fork. Check exec when B2 implements it. Deny arbitrary subject selection.
  Exercise queued requests across switches, delay, client exit, cancellation,
  process and handle reuse and supervisor replacement. Measure message
  size, throughput and tail latency with and without identity queries.
  The [protected subject protocol](../specs/subjects.md) passed host
  IPC, job, service and coroutine tests and KVM construction, adoption,
  requests and storage. Unassigned and issued subjects follow direct
  and delegated launches. Failed publication leaves consent usable.
  V3 and V4 subsequently assigned the issuer to the identity service.
  The trusted console holds the account management badge.
- [ ] **M2. Accounts and groups.** A replaceable identity service owns
  stable user and group IDs, supplementary membership, disabled accounts
  and generation-safe deletion. Give account administration distinct
  rights. Provide real, effective and saved IDs, user and group lookup,
  reentrant interfaces and thread-safe enumeration via libc. Exercise
  large, sparse populations, duplicate names and concurrent changes.
  Rebuild immutable revisions before enabling login after recovery.
  The account engine passed corruption, password rotation, disable,
  duplicate-name, sorted membership and allocation rollback checks.
  The [account service](../specs/identity.md) passed V4 and the C
  reentrant user and group queries ran under KVM. Run
  `xmake test account-contracts/accounts`. Deletion, enumeration and
  separate saved IDs remain open.
- [ ] **M3. Files and namespaces.** Extend retained tmpfs metadata with
  owner, group, mode and directory inheritance. Apply umask, directory
  search, create, sticky deletion and rename checks, ownership changes
  and permission updates. Recheck both directories on replacement.
  Enforce a per-session root, working directory and authorized mounts
  when resolving absolute paths, relative paths and parent traversal.
  Keep FAT32 private or mount with explicit synthetic ownership and masks.
  Verify open-unlinked descriptors survive replacement, mode change,
  credential switch and service recovery under the chosen open policy.
  [V5](root-volume.md) verified the single-console policy with real
  users and open clients. A rename-stable directory handle, mount
  transitions inside a walk and per-session views remain open.
- [ ] **M4. Authentication and login.** Isolate account enrollment,
  authentication and session creation. Use a reviewed password verification
  library and an approved entropy source before storing credentials.
  No default passwords. Keep secrets out of command lines, logs, application
  grants and ordinary file views. Rate-limit attempts, disable terminal
  echo for secret entry and restore it on every exit. Validate revocation,
  locked accounts, failed launch, concurrent sessions, logout, reboot and
  the independent operator console. Persistent account data needs a
  protected store with verified crash behavior.
  Local login and persistence passed [V3 and V4](root-volume.md).
  Concurrent independent terminals and their cleanup are still pending.
- [ ] **M5. Transitions.** Implement checked real, effective and saved ID
  transitions, group changes, permanent drops and explicitly authorized
  switches. Apply the complete change to all threads. Reconcile inherited
  capabilities, pending I/O, descriptors, namespace, environment and
  executable trust. Race transitions with fork, exec and faults. Verify
  that dropping authority cannot silently regain it and UID zero alone
  authorizes no management, device, power or credential operation.
- [ ] **M6. Resource isolation.** Carry an explicit accounting domain
  through spawn, fork and allocation. Charge CPU, pages, tasks, ports,
  queued I/O, handles and storage to the responsible budget. Distinguish
  shared pages from private COW growth. Bound local work under pressure.
  Run two independent sessions with mixed contention, exits, exhausted
  budgets and service crashes. Check fairness, latency, denial scope,
  exact recovery, absence of stale cross-session state and console progress.

## Native Coreutils before Bash

Follow [ADR-0025](../adrs/0025-coreutils.md). Use the native C++26
interfaces directly. Keep command images usable from any authorized
launcher. Preserve the completed dependency probes below.

- [x] **N1. Launch text.** Share a checked inline and extended command
  contract for foreground and background jobs. Check CWD and umask,
  immutable arguments, quoting, length boundaries, cancellation,
  delegated launch, manager replacement, dynamic startup and fork.
- [x] **N2. Native programs.** Package separate ELF utilities for file
  listing, reading, inspection and edits, copying, links, synchronization,
  user and group queries, volume information and text output. Reuse
  native clients and one error convention. Keep privileged session and
  recovery operations in the shell.
- [x] **N3. Integration.** Check direct execution, `run`, `bg`, long
  and relative names, unusual path components, unassigned access, both
  authenticated users, lease cleanup and the diskless recovery path.
  Measure archive growth and command cost. Preserve independent tests
  of service performance without coupling them to command launch time.
  KVM covered the 23 independent executables, multi-page startup and
  rollback, direct and background launch, real login, cross-mount copy,
  hard and symbolic aliases, missing operands, permission preservation,
  foreground interruption and manager adoption. Host job, runtime,
  service, tmpfs and FAT32 contracts passed ASan, UBSan and leak checks.
  See [command measurements](../benchmarks/system/coreutils.md) and
  the [verification matrix](../verification.md).

## Bash, Readline and utilities

- [x] **B0. Upstream probe now.** Verify and pin a pristine GNU release.
  Build generators for the host. Use only target headers, CRT and archives
  for application probes. Compare the upstream default configuration with
  a reduced shell. Record the first real dependency failures and the
  exact compiler and configure inputs. Publish the next general libc
  dependencies. [The first probe](../benchmarks/bash-probe.md) passed
  both configure steps and all four host generators. The default build
  stopped at `locale.h` and the reduced build at `sys/stat.h`. Five of 26
  control programs resolved their symbol in the target libc. This is
  a dependency baseline. [The second probe](../benchmarks/bash-probe.md#integrated-c-library)
  resolved 15 of 26 controls in both sysroots. Both builds reached
  `sys/stat.h`. Only the generated syntax data object compiled among
  the ten sampled targets. [The third probe](../benchmarks/bash-probe.md#root-volume-and-local-accounts)
  resolved 17 controls and reached `signal.h` in both profiles.
  No guest has executed Bash at this point.
- [ ] **B1. C core and builtins.** Supply the headers, declarations and
  implemented operations identified by B0. Bring up argument processing,
  environment, command parsing, variables, arithmetic, quoting, functions,
  loops, traps as supported and correct nonzero exit status. Require real
  target execution for every claimed feature. Keep full and reduced
  feature evidence separate. The first target slices supply a real
  C/POSIX locale, integer conversion, byte classification, nonlocal
  jumps, calendar functions, mutable environment and file descriptors. KVM verified the
  contracts independently of Bash. Metadata and user lookups now
  work. Start the next build with the real signal and directory
  contracts. Do not provide a successful no-op signal handler.
- [ ] **B2. Files and programs.** After R7, validate directory enumeration,
  metadata, descriptor flags, redirection, scripts, working directory and
  PATH lookup. Implement process replacement, child collection, error
  propagation and close-on-exec using the native loader. Prove failed exec
  preserves the old image. Run independently built external commands.
- [ ] **B3. Composition.** Provide bounded pipes, EOF and broken-reader
  handling, atomic writes, duplicated descriptors, wait and interruption,
  process signals and masks. Test pipelines, background tasks, command
  substitution, simultaneous writers, child death, cancellation and
  complete cleanup. Map blocking APIs onto native async operations.
- [ ] **B4. Interactive shell.** Supply sessions, process groups,
  foreground handoff, canonical and raw terminal modes, window size,
  stop, continue and hangup. Use Readline with a reviewed terminal
  capability provider. Check prompt editing, history, completion, signal
  delivery, suspend, jobs, fg, bg and return of the terminal after a
  foreground fault. Verify the native console with the shell unavailable.
- [ ] **B5. Real users and utilities.** Exercise login through M4 with
  the granted root, working directory, umask, environment, terminal and
  budgets. Include a reviewed command set with file, directory and text
  tools. Exercise scripts with pipelines, redirections, permissions and
  failures. Run applicable upstream tests unmodified and list every
  unsupported or skipped category. Complete the source and license review
  before any redistribution.

## How to accept a slice

Use host models and sanitizers for data and lifetime invariants. Use
KVM to validate the native ABI, asynchronous behavior and fault recovery.
Include private volumes, separate sessions and workloads outside the
development cases. Preserve historical [baselines](../benchmarks/baselines.md).
Compare CPU work and memory before and after changing a common path.
Reuse unchanged binaries and inputs. Stop each probe once it has located
the next missing contract. Keep raw logs and source archives in ignored
storage. Update this list and the supported interface after a real gate.
