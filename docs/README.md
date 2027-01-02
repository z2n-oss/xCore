# xCore documentation

## Start here

| If you want to… | Read |
| --- | --- |
| Build the system and try the serial shell | [First boot](guide.md) |
| Use independent file and identity commands | [Native Coreutils](specs/coreutils.md) |
| Follow a command through the kernel and user services | [Architecture tour](architecture.md) |
| Run tests or interpret measurements | [Verification guide](verification.md) |
| Understand project scope and acceptance criteria | [System specification](specs/xcore.md) |

## Technical references

- [Boot protocol](specs/boot.md) covers the XCBP record, machine state and image formats.
- [Resource and I/O model](adrs/0019-resources.md) separates discovery, authorization, lifetimes and file descriptors.
- [Ext2](specs/ext2.md) and [accounts](specs/identity.md) describe persistent state, recovery, file permissions and local login.
- [Root volume and local sessions](plans/root-volume.md) tracks ext2, persistent authentication and Unix permission checks.
- [Storage and isolation plan](plans/resources.md) covers tmpfs growth, isolated block I/O, FAT32 and their acceptance tests.
- [Threads in the sysroot](specs/threads.md) covers collection, synchronization, key cleanup and final process exit.
- [Hosted runtime audit](plans/hosted-audit.md) tracks remaining assumptions from freestanding C++.
- [Process and request subjects](specs/subjects.md) explain credential snapshots, explicit issuance and launch on behalf of a client.
- [Capability ownership](specs/capabilities.md) describes grants, delivery, rollback and withdrawal.
- [PCIe assignment](specs/pci.md) covers device selection, DMA translation, interrupt remapping and revocation.
- [Block I/O](specs/block.md) and [FAT32](specs/fat32.md) describe the isolated driver and separate FAT32 volume tests.
- [Open file descriptions](specs/descriptors.md) explains native transfers, libc descriptors, shared offsets and exit recovery.
- [Volatile storage](specs/tmpfs.md) describes sparse files, service recovery and open-unlinked lifetime.
- [User services](specs/services.md) covers the manifest, supervisor, lifecycle and job scheduling.
- [Checked formatting](specs/diagnostics.md) covers bounded text and diagnostic output.
- [Native runtime](specs/runtime.md) covers address spaces, process creation, ELF, TLS and linking.
- The [pre-C3 kernel review](kernel-review.md) records the former global scheduler gate and IPC trade-offs. See [current ownership](architecture.md#inside-a-process) for the replacement.
- [System and kernel benchmarks](benchmarks/README.md) cover commands, storage, application probes, kernel indexes and trace replay.
- [Performance baselines](benchmarks/baselines.md) track the strongest measurements across stages and how to investigate regressions.
- [Architecture decisions](adrs/README.md) explain the design choices and trade-offs.
- [Simplicity and performance](adrs/0011-simplicity.md) explains how xCore evaluates and removes optional mechanisms.
- [Thread context experiments](plans/thread-context.md) cover live register reuse, hardware costs, the native TCB and thread lifetime.
- [Runtime foundations](plans/foundations.md) ties C++ specialization, diagnostics, CPU state and capability lifetime to acceptance tests.
- [Users, sessions and Unix applications](plans/users-and-shell.md) tracks credentials, file permissions, login, GNU Bash and Readline.
- [Using the C sysroot](specs/libc.md) covers supported entry points, exported functions and current limits.
- [C conversions and streams](specs/libc-io.md) covers integer parsing, calendar conversion, output formatting and stdio.
- [Native libc roadmap](plans/libc.md) tracks the sysroot, C and POSIX source compatibility and hosted C++.
- [Architecture stabilization plan](plans/stabilization.md) describes module boundaries, ownership and the verification sequence.
- [Capacity and ownership](plans/capacity.md) tracks the removal of system-wide storage limits and identity coupling.
- [Coordination experiments](plans/concurrency.md) track CPU ownership, shared operations and service concurrency.
- [CPU placement and address waits](plans/placement-and-waits.md) covers placement hints, wake ownership and index selection.
- [Process construction and service recovery](plans/construction.md) separates root bootstrap, application loading and replaceable supervision.
- [User coroutine plan](plans/coroutines.md) defines how C++ tasks own frames, tickets and cancellation on one thread.

## Project maintenance

See [the changelog](../CHANGELOG.md) for changes and [the release workflow](releases.md)
for version approval and Git conventions. Use the [specification](specs/TEMPLATE.md),
[plan](plans/TEMPLATE.md) and [decision](adrs/TEMPLATE.md) templates when
a change needs a new document.

## For coding agents

Read [AGENTS.md](../AGENTS.md) and the [implementation log](plans/xcore.md#agent-handoff)
before editing. Keep this map current when directories or workflows change.
Keep execution logs and agent handoffs separate from reader guides.
The [test and architecture review](plans/review.md) tracks coverage,
retained experiments and remaining risks.

### Working on a change

1. **Before starting**, read the relevant documents and check the implementation. Reuse existing documents where possible. A small correction may need only an edit to the affected file.
2. **During the work**, save agreed behavior in the spec and significant architectural decisions in ADRs. For multi-step tasks, update the plan as steps finish or blockers appear. Keep the changelog current.
3. **At each checkpoint**, run the relevant checks and record the results. Compare the outcome with the acceptance criteria. If work remains, leave the next action and any verification gaps in the plan.

### Creating a document

Copy the relevant `TEMPLATE.md`, replace the prompts, and remove unused sections. Use a short, descriptive filename such as `specs/csv-export.md` or `plans/csv-export.md`. Follow the [ADR numbering rules](adrs/README.md) for decisions.

Link related documents with relative paths. Keep each fact in one place so a plan can point to a spec without repeating its requirements.
