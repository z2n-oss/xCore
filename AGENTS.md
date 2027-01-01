# Agent instructions

- Write repository content and commit messages in English.
- Keep build targets, dependencies and compiler settings in xmake. Use Python or Bash for standalone host scripts.
- Run `xmake lint` for [clang-format](.clang-format) and [clang-tidy](.clang-tidy). Keep pointers right-aligned (`Type *name`).
- Use KVM for guest development tests. Run the relevant checks and reuse results for byte-identical artifacts with unchanged test inputs. TCG is a fallback.
- Preserve [performance baselines](docs/benchmarks/baselines.md). Compare with the previous stage and earlier best results. Investigate, optimize and retest repeatable losses before accepting a change.
- Follow [ADR-0011](docs/adrs/0011-simplicity.md). Improve algorithms, data layout and ownership first. Never specialize code or tune constants to a benchmark, CPU count, topology or traffic pattern. Share semantics across paths.
- Isolate each cache, predictor, synchronization primitive and special path. Preserve proven general gains. Require evidence for removals too. Prefer simpler designs at comparable performance. Validate independently and review coupling and redundant work at each stage.
- Prefer CPU-local ownership and asynchronous handoff. Avoid global locks. Use lock-free publication or narrow object locks with explicit progress and reclamation rules.
- Keep object storage, lifetime, identity, synchronization and quotas independent. Bound local operations explicitly. Avoid [system-wide capacity assumptions](docs/plans/capacity.md).
- Prefer RAII for ownership and rollback. Keep explicit transfers at resource boundaries.
- Start with the [documentation map](docs/README.md). Save decisions, progress, and check results as you work so others can resume without the chat.
- Track evidence used by documentation and baselines in Git. Keep [active work and recovery archives](docs/benchmarks/baselines.md#local-storage) under ignored `artifacts/benchmarks/`. Remove obsolete exports and scratch trees. Before each handoff check volatile `/tmp` and verify needed copies on persistent storage.
- Keep reader guides separate from agent instructions. Label agent-only sections and handoff notes explicitly.
- Update this file when project-wide rules change. Keep it brief. Put details and less frequent instructions in `docs/`.
- Edit an architecture decision record (ADR) freely until its first SemVer release commit. After that, [supersede it with a new ADR](docs/adrs/README.md) and leave the original untouched.
- Use Git with [Conventional Commits](docs/releases.md#between-releases). Keep the [Unreleased changelog](CHANGELOG.md#unreleased) current.
- When changes warrant a release, [propose a version](docs/releases.md#proposing-a-version) and ask the user. Wait for explicit approval before changing the version.
- Keep ordinary commits local. Push only for an [approved SemVer change](docs/releases.md#releasing-an-approved-version).
