# ADR-0013 — Limit specialization and share bounded formatting

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

The first release generated a type for each format literal and
instantiated output operations at each buffer size. It also used
inheritance to reach ordered range operations from two storage modes.
The [original measurements](../benchmarks/coordination/integration/diagnostics.md)
show that a small source abstraction can materially affect resident
bytes, cold start and stack use.

## Decision

Prefer composition. Represent a policy in a type when the representation,
lifetime rules or a measured hot loop really depend on it. Keep ordinary
data, format text and unrelated capacities out of template arguments.
Separate typed admission and storage from a shared implementation. Keep
object lifetime and guard order with the owner. Preserve useful static
dispatch and types that make invalid calls unrepresentable.

A bounded writer borrows its storage. The owner supplies the extent, the
writer maintains the produced length and overflow state. Use standard
views where supported. Keep a small integer-only view at the kernel
boundary when hosted headers are unusable. A checked literal receives
argument types through deduction. Validate in constant evaluation and
pass plain fields and values to a single renderer. Use one grammar for
checking and writing. No heap allocation, global scratch or string
non-type template arguments. Text rendered at runtime is data.

Logging selects severity before evaluating arguments. The build selects
a minimum of Verbose, Debug, Info, Warning, Error, Fatal or Off. Default
to Verbose for debug and Info for release. Keep the call-site macro
limited to erasing disabled expressions. Separate rendering, routing and
the decision to halt. Ordinary shell output remains available with
logging off. Panic writes an emergency literal independently of logging,
locks, services and the allocator. Hosted programs should prefer the
standard library as it becomes available.

## Alternatives

Replacing every template with a function pointer adds indirect calls to
some short loops. Templating a parser on every message duplicates work
and symbols. Reusing a hosted formatter during early boot would bring
in runtime dependencies before their initialization.

## Consequences

Measure both translation-unit and linked costs. Inspect compiler traces,
unique specializations, disassembly, text, read-only data, frames and
runtime outcomes. Compare the same inputs, preserve type checks and
record reasons for retaining specializations. See the [review and
acceptance sequence](../plans/foundations.md).
