# Architecture decision records

Use an ADR to explain a choice that affects future work, such as a public interface, storage model, or dependency that would be costly to replace.

## Decision index

| Decision | First release | Superseded by |
| --- | --- | --- |
| [ADR-0001 — Boot x86-64 through UEFI on headless QEMU](0001-boot-platform.md) | Unreleased | |
| [ADR-0002 — Isolate services behind asynchronous capabilities](0002-user-services.md) | Unreleased | |
| [ADR-0003 — Keep tmpfs data alive for one boot](0003-tmpfs-lifetime.md) | Unreleased | |
| [ADR-0004 — Separate boot adapters from the kernel with XCBP](0004-boot-protocol.md) | Unreleased | |
| [ADR-0005 — Separate address-space work from scheduling](0005-smp-transitions.md) | Unreleased | |
| [ADR-0006 — Give each thread a pair of message rings](0006-async-rings.md) | Unreleased | |
| [ADR-0007 — Resolve memory through address-space intervals](0007-memory.md) | Unreleased | |
| [ADR-0008 — Split executable loading and native dynamic linking](0008-linking.md) | Unreleased | |
| [ADR-0009 — Delegate device ranges and interrupts with capabilities](0009-device-authority.md) | Unreleased | |
| [ADR-0010 — Drive user services from a boot manifest and events](0010-supervision.md) | Unreleased | |
| [ADR-0011 — Keep performance changes simple and general](0011-simplicity.md) | Unreleased | |
| [ADR-0012 — Keep recovery resources independent of the service manager](0012-root-recovery.md) | Unreleased | |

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
