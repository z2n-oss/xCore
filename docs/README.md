# Documentation map

Use the [agent instructions](../AGENTS.md) for project-wide rules. Keep this map current when directories or workflows change.

| Location | Purpose |
| --- | --- |
| [`specs/`](specs/) | Define behavior, scope, and acceptance criteria with the [spec template](specs/TEMPLATE.md). |
| [xCore specification](specs/xcore.md) | Check the scope and acceptance criteria for the operating system. |
| [xCore Boot Protocol](specs/boot.md) | Implement an adapter and check the x86-64 entry state. |
| [Native runtime](specs/runtime.md) | Check the VM, ELF, TLS and process contracts. |
| [libc port plan](plans/libc.md) | Track prerequisites and tests for a future POSIX-facing runtime. |
| [`plans/`](plans/) | Track steps, checks, and remaining work with the [plan template](plans/TEMPLATE.md). |
| [xCore plan](plans/xcore.md) | Follow the initial OS implementation and verification. |
| [`adrs/`](adrs/README.md) | Look up architectural decisions or record a choice with the [ADR template](adrs/TEMPLATE.md). |
| [`releases.md`](releases.md) | Follow the Git, version approval, and push rules. |
| [`../CHANGELOG.md`](../CHANGELOG.md) | Record notable changes under [Unreleased](../CHANGELOG.md#unreleased). |

## Working on a change

1. **Before starting**, read the relevant documents and check the implementation. Reuse existing documents where possible. A small correction may need only an edit to the affected file.
2. **During the work**, save agreed behavior in the spec and significant architectural decisions in ADRs. For multi-step tasks, update the plan as steps finish or blockers appear. Keep the changelog current.
3. **At each checkpoint**, run the relevant checks and record the results. Compare the outcome with the acceptance criteria. If work remains, leave the next action and any verification gaps in the plan.

## Creating a document

Copy the relevant `TEMPLATE.md`, replace the prompts, and remove unused sections. Use a short, descriptive filename such as `specs/csv-export.md` or `plans/csv-export.md`. Follow the [ADR numbering rules](adrs/README.md) for decisions.

Link related documents with relative paths. Keep each fact in one place so a plan can point to a spec without repeating its requirements.
