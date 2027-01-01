# Process construction and service recovery

This work follows the [thread lifetime checkpoint](thread-context.md)
at `5fcb659` and precedes C7. Both changes are required for 0.1.0.
Read [executable loading](../adrs/0008-linking.md) and
[root recovery](../adrs/0012-root-recovery.md) together.

## Implementation order

- [ ] **L1. Bootstrap.** Let the boot adapter select the root from
  configuration and pass its validated byte extent and immutable payload
  through XCBP. The kernel accepts a static x86-64 ET_EXEC root with
  page-disjoint PT_LOAD ranges, a file-backed executable entry and
  checked user permissions. Reject dynamic roots. Keep TLS, relocations,
  archive lookup and interpreter policy outside the kernel. Prove the
  contract with malformed records and both firmware packages.
- [ ] **L2. Process transaction.** Separate authority, inherited grants,
  entry and stack from opaque user startup data. A construction request
  describes mapping sources, private initialization, snapshots, shared
  objects, writes and final seals. Validate each captured value, ownership,
  W^X, user bounds, permissions and alignment. Prepare the unpublished
  address space and thread, then commit together. An early return must
  release mappings, grants, port reservation, identity and execution slot.
  Check denial, malformed late operations and recovery of the same port.
- [ ] **L3. User ELF.** Put address planning, segment generation, static
  RELA/RELR, TLS description, PT_INTERP and RELRO in a reusable C++26
  library. Make the byte source and dependency lookup explicit. Keep
  dynamic symbol resolution, library relocation and constructor order
  in the target process. Verify ordinary static executables, static and
  interpreted PIE, invalid images, missing modules, symbols and TLS
  destructors. Delete the former kernel application loader.
- [ ] **R1. Split authority.** A static init holds stable ports, the
  boot payload, device grants, tmpfs backing and recovery resources.
  Delegate limited launch, binding and management rights to the separate
  manager. Bind a replacement to the same management port. Neither
  ordinary IPC nor application launch goes through init. Restrict both
  privileged program names and reject attempts to broaden delegated rights.
- [ ] **R2. Reconcile.** Retain launch and exit facts through acknowledgement.
  Restore committed per-unit intent, deadlines, rate history and active
  process identities. Rebuild dependent counts, timers and process indexes
  before dispatch. Reconcile publication races, exits during downtime and
  a restart during shutdown. Keep a single foreground result per shell
  identity and job number. Reattach with a new ticket. Report other lost
  replies without replaying mutations.
- [ ] **R3. Integration.** Inject manager failures with live services, a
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
