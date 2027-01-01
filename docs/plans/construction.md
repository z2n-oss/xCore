# Process construction and service recovery

This work follows the [thread lifetime checkpoint](thread-context.md)
at `5fcb659` and precedes C7. Both changes are required for 0.1.0.
Read [executable loading](../adrs/0008-linking.md) and
[root recovery](../adrs/0012-root-recovery.md) together.

## Implementation order

- [x] **L1. Bootstrap.** Let the boot adapter select the root from
  configuration and pass its validated byte extent and immutable payload
  through XCBP. The kernel accepts a static x86-64 ET_EXEC root with
  page-disjoint PT_LOAD ranges, a file-backed executable entry and
  checked user permissions. Reject dynamic roots. Keep TLS, relocations,
  archive lookup and interpreter policy outside the kernel. Prove the
  contract with malformed records and both firmware packages.
- [x] **L2. Process transaction.** Separate authority, inherited grants,
  entry and stack from opaque user startup data. A construction request
  describes mapping sources, private initialization, snapshots, shared
  objects, writes and final seals. Validate each captured value, ownership,
  W^X, user bounds, permissions and alignment. Prepare the unpublished
  address space and thread, then commit together. An early return must
  release mappings, grants, port reservation, identity and execution slot.
  Check denial, malformed late operations and recovery of the same port.
- [x] **L3. User ELF.** Put address planning, segment generation, static
  RELA/RELR, TLS description, PT_INTERP and RELRO in a reusable C++26
  library. Make the byte source and dependency lookup explicit. Keep
  dynamic symbol resolution, library relocation and constructor order
  in the target process. Verify ordinary static executables, static and
  interpreted PIE, invalid images, missing modules, symbols and TLS
  destructors. Delete the former kernel application loader.
- [x] **R1. Split authority.** A static init holds stable ports, the
  boot payload, device grants, tmpfs backing and recovery resources.
  Delegate limited launch, binding and management rights to the separate
  manager. Bind a replacement to the same management port. Neither
  ordinary IPC nor application launch goes through init. Restrict both
  privileged program names and reject attempts to broaden delegated rights.
- [x] **R2. Reconcile.** Retain launch and exit facts through acknowledgement.
  Restore committed per-unit intent, deadlines, rate history and active
  process identities. Rebuild dependent counts, timers and process indexes
  before dispatch. Reconcile publication races, exits during downtime and
  a restart during shutdown. Keep a single foreground result per shell
  identity and job number. Reattach with a new ticket. Report other lost
  replies without replaying mutations.
- [x] **R3. Integration.** Inject manager failures with live services, a
  background process, an interrupted foreground request, disabled units
  and a pending timer. Compare PIDs, data, single execution, readiness,
  exit status, resource counts and application progress before and after
  replacement. Include the original serial and filesystem failures,
  ordered power-off and reboot isolation.

## Experiment limit

Use the existing KVM driver and pinned release builds. Record bootstrap
to shell and repeated native launch times against the preceding build,
including a dynamically linked program. Use paired boot orders and an
independent SMP or mixed workload. Check the kernel's remaining imports
and ownership paths. Investigate a reproducible loss with one isolated
general correction and one confirmation series. Record residual costs.
Reopen only for a correctness failure or evidence of a material blocker
to the release. No parameter sweep or new data structure tournament.

## Verification for coding agents

The pre-migration control passed the host ownership and IPC sanitizer
runs, all 25 script tests, the 130-header isolation scan, 1,147 local
links, lint on 172 translation units and KVM volume, SMP, population
and loader. See [the T4 study](../benchmarks/coordination/threads/README.md).

### L1–L3 checkpoint

The `loader` capture follows the `prior` T4 control in the launch study.
Both firmware packages, SMP, loader, requests, services and the alternate
construction root passed on KVM. The latter verifies failed shared writes,
a late seal violation, a non-executable entry and an invalid context.
Two valid launches reuse the same port. Their shared page stays read-only,
their snapshots diverge privately and an initializer crosses a page.
Host boot, runtime, ownership, IPC and service contracts passed. ASan,
UBSan and leak checks passed for the first four, plus TSan for ownership
and IPC. All 25 script checks and the 137-header isolation scan passed.
The linked kernel contains only the root and header ELF parsers. Compare
startup after the split using the three saved artifacts in one series.

Clang's analyzer could not prove that the final affinity word was
nonempty when entering a freshly committed process. Give empty, partial
and full bitmap masks defined values in a shared constexpr operation.
The `bounded` capture has the same boot archive as `loader`. Registry,
interrupt, device and shootdown contracts and KVM construction, SMP
and 65-vCPU affinity checks passed.

An explicit empty-string-table check resolved a second static analyzer
diagnostic. Only `ld-xcore` changed in the archive. The runtime host
contract, its targeted clang-tidy run and KVM loader and single-file
EFI tests passed. Use the resulting `elf` capture for the paired series.
Run the full lint command again after the manager split.

### R1–R3 checkpoint

Init launches only the manager, retains ports, device and memory
grants and records opaque process identities. The manager holds
non-transitive authority, describes application address spaces and
sends direct grants. A rejected long-poll arrangement disturbed
live request counts. The accepted delivery page uses an acknowledged
sequence and coalesced notifications. A stopped manager leaves its
clients and children alive. See the [recovery contract](../specs/services.md#replacing-the-manager)
and [launch evidence](../benchmarks/coordination/launch/README.md).

The alternate construction root checked non-transitive delegation,
failed hardware and power requests and ordered label and exit delivery.
The separate adoption volume interrupted two pending controls while
a foreground process ran. Its PID survived and the shell interrupted
that job after recovery. Volume and services retained healthy PIDs,
files, disabled units, restart limits, background work and timers.
No test-only capabilities or processes are present in the normal shell.

All ten affected KVM cases passed on the echo build. After the
analyzer prompted a defensive sequence check, the service host test
and KVM adoption, services, SMP and volume passed again. Host
ASan, UBSan and leak checks passed on the service, foreground and
IPC contracts. IPC also passed TSan. The service microbenchmark
matched all 50 seed-one checksums. The layout check covered 142
headers and all 25 script tests passed.

The cleanup review removed the old combined supervisor entry point,
shared the PID index and ELF build rules, and checked the control
boundary. Retain the small per-record duplication for crash recovery.
No cross-boot persistence or arbitrary checkpoint repair is assumed.

The final `xmake lint` pass checked 182 translation units. The
supervisor query trace returns its known index after validating the
lookup, avoiding a redundant dereference. All 50 seeded checksums
still match the recorded `tuned` trace.

### First-release construction review

Generate resident COW leaves from the destination VMA's permissions.
Permissions on an existing frame must match what a demand fault would
install. An alternate root now adds a sparse full-address-space
reservation, checks `no_memory` for startup allocation and verifies
faults at both addresses of an inaccessible two-page snapshot. The
first page is resident and the second untouched. Reuse the same port
after failure. KVM construction, volume and SMP passed. Host ownership
also passed ASan, UBSan, leak checks and TSan. No kernel source imports
the archive directory.

The user ELF planner checks the low gap before moving past a fixed
image. Host tests place the main program and interpreter at the user
ceiling in turn. Both cases passed the runtime contract with ASan,
UBSan and leak checks. KVM construction, loader and standalone EFI
passed.

### First-release recovery review

Keep the old foreground PID after losing its shell until the matching
exit, including across an interrupted stop. This prevents a stale
foreground process from matching a later launch in the census. The
one active shell can replace its own identical readiness query when
a cancelled watch has left a token in the manager. Preserve the old
deadline. Report that a unit is unavailable separately from losing
the control connection. The service and job contracts passed, including
manager loss during detach. ASan, UBSan and leak checks passed for
services and the file protocol. Adoption, requests, services and
volume passed on KVM.

Init has access to the emergency allocation budget. Birth registration
in its PID ledger still needs memory. If that budget is exhausted too,
the root cannot safely acknowledge new births. Its failure remains
fatal. A policy for earlier admission backpressure belongs with
resource accounting.

The foreground reattachment test now covers exhaustion of the automatic
reconnect window. Keep the unresolved JobId at the prompt and allow
`fg` to resubscribe without a second launch. A one-off KVM build delayed
manager replacement by seven seconds. The shell blocked a duplicate
launch, read NOTICE, reattached to the original spinner, delivered Ctrl+C
and ran a queued greeting. Removed the delay. Normal adoption, requests,
services, mixed and volume passed. Jobs and services also passed ASan,
UBSan and leak checks.
