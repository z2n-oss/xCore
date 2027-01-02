# Architecture decision records

Use an ADR to explain a choice that affects future work, such as a public interface, storage model, or dependency that would be costly to replace.

## Decision index

| Decision | First release | Superseded by |
| --- | --- | --- |
| [ADR-0001 — Boot x86-64 through UEFI on headless QEMU](0001-boot-platform.md) | 0.1.0 | |
| [ADR-0002 — Isolate services behind asynchronous capabilities](0002-user-services.md) | 0.1.0 | |
| [ADR-0003 — Keep tmpfs data alive for one boot](0003-tmpfs-lifetime.md) | 0.1.0 | [ADR-0020](0020-storage.md) |
| [ADR-0004 — Separate boot adapters from the kernel with XCBP](0004-boot-protocol.md) | 0.1.0 | |
| [ADR-0005 — Separate address-space work from scheduling](0005-smp-transitions.md) | 0.1.0 | |
| [ADR-0006 — Give each thread a pair of message rings](0006-async-rings.md) | 0.1.0 | |
| [ADR-0007 — Resolve memory through address-space intervals](0007-memory.md) | 0.1.0 | |
| [ADR-0008 — Split executable loading and native dynamic linking](0008-linking.md) | 0.1.0 | |
| [ADR-0009 — Delegate device ranges and interrupts with capabilities](0009-device-authority.md) | 0.1.0 | |
| [ADR-0010 — Drive user services from a boot manifest and events](0010-supervision.md) | 0.1.0 | |
| [ADR-0011 — Keep performance changes simple and general](0011-simplicity.md) | 0.1.0 | |
| [ADR-0012 — Keep recovery resources independent of the service manager](0012-root-recovery.md) | 0.1.0 | |
| [ADR-0013 — Limit specialization and share bounded formatting](0013-cpp-boundaries.md) | Unreleased | |
| [ADR-0014 — Keep the kernel integer-only and own extended state explicitly](0014-extended-state.md) | Unreleased | |
| [ADR-0015 — Build one native user runtime for C and hosted C++](0015-libc.md) | Unreleased | |
| [ADR-0016 — Separate handle lifetime, authority and revocation](0016-capability-lifetime.md) | Unreleased | |
| [ADR-0017 — Give civil time to an independent user service](0017-civil-time.md) | Unreleased | |
| [ADR-0018 — Anchor service leases to a stable capability](0018-service-leases.md) | Unreleased | |
| [ADR-0019 — Compose resources through explicit authority and asynchronous I/O](0019-resources.md) | Unreleased | |
| [ADR-0020 — Isolate storage devices and separate durable volumes from tmpfs](0020-storage.md) | Unreleased | [Default mounts](0023-root-volume.md) |
| [ADR-0021 — Inherit protected credentials and delegate authority separately](0021-credentials.md) | Unreleased | |
| [ADR-0022 — Use unmodified GNU Bash to test the native source interface](0022-applications.md) | Unreleased | |
| [ADR-0023 — Mount an ext2 root through user-space capabilities](0023-root-volume.md) | Unreleased | |
| [ADR-0024 — Verify local passwords and issue protected sessions](0024-local-sessions.md) | Unreleased | |
| [ADR-0025 — Launch native utilities independently of the shell](0025-coreutils.md) | Unreleased | |

## Recording a decision

1. Copy the [template](TEMPLATE.md) to `NNNN-short-title.md`. Start at `0001` and use the next unused number. Match the title and filename to the same decision.
2. Describe the constraints, alternatives, decision, and consequences. Link the relevant specs or plans.
3. Add a link to the decision in the index above. Set **First release** to `Unreleased` and leave **Superseded by** empty.

## Release boundary

An ADR is freely editable until the first [release commit](../releases.md) that contains it. Ordinary Git commits do not freeze it. Record its first version in the index as part of that release commit.

From that commit onward, keep the original file and path unchanged, even for corrections or status updates. This takes effect locally, before any tag or push. The index and template remain editable.

## Superseding a released decision

Create a new ADR with the next number. Link to the old ADR in **Supersedes**, explain what changed, and describe any migration. In the index, link the old row's **Superseded by** cell to the new ADR and add the new row.

For example, if ADR-0007 replaces ADR-0003, the new file links back to ADR-0003 and the index points readers forward to ADR-0007. ADR-0003 stays intact.
