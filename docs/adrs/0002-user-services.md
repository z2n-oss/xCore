# ADR-0002 — Isolate services behind asynchronous capabilities

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

[xCore](../specs/xcore.md) needs independently replaceable components and a
small set of privileged mechanisms. A crashed service must have a well-defined
failure boundary, including while another CPU is running its clients.

## Decision

Keep address spaces, scheduling, authority checks, interrupt delivery, root
bootstrap, process construction and IPC in the kernel. The initial user
process holds stable resources. A [replaceable manager](0012-root-recovery.md)
owns process policy and service supervision. Run the serial driver, file system, shell and
applications as separate user processes.

Give each process a private table of capabilities. Use bounded asynchronous
queues with explicit backpressure, correlated responses and waitable events.
The kernel authenticates message origin and enforces reply authority.
Services can take an event, update their state and return to their event loop.

Handle invalid syscall arguments, denied capabilities, full queues and memory
pressure as errors. A fatal user exception ends the affected process. Stop its
threads, release its resources, notify the supervisor and complete outstanding
client requests with a peer failure. Leave restart and data recovery decisions
to user space. A fatal kernel exception requires a diagnostic and a stop.

## Alternatives

A synchronous rendezvous would need a separate way to handle independent
events while waiting for a response. A global registry that granted access by
name or process ID would make service discovery a source of implicit authority.
Kernel-resident drivers would widen the effect of a driver fault.

## Consequences

Lifecycle rules must cover outstanding work, full queues and endpoint
replacement. User libraries may provide blocking convenience operations while
retaining the ability to submit multiple requests before waiting.
