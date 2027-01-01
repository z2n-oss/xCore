# ADR-0006 — Give each thread a pair of message rings

- **Decided on** 2026-12-30
- **Supersedes** None

## Context

[Asynchronous service boundaries](0002-user-services.md) require batching,
bounded memory, waitable events and a client-visible result when a server dies.
The microkernel has no reason to interpret file or terminal operations.

## Decision

Keep the published thread owner in its permanent directory cell. It
names a [process gate](0005-smp-transitions.md#task-identity-and-lifetime).
Cover the gate and check the published owner again before following
the thread binding. Then check the request's full identity. A listener has a reserved server
and a separately published destination. A launch holds the reservation
while its image is being built, releases it on rollback and stays hidden
until readiness. A sender can retain its handle through replacement.
Each accepted request still belongs to exactly one server incarnation.

Each thread has a writable submission page and a read-only completion page.
One kernel-only page backs undelivered events for the thread's credits.
Allocate it with the rings. The target links each active credit once in
submission order. The unread inbox is a suffix of this list. Reception
moves the suffix cursor. Withdrawal of any credit unlinks it in constant
time, advancing the cursor first if needed. Only after unlinking every
credit may thread retirement return the page.
A new thread can start with an empty sequence because its TID includes
a fresh generation.

The user C++ event loop publishes an ordered batch and consumes events with
acquire/release operations. A single entry into the kernel submits work,
collects available events and optionally waits until an absolute
[monotonic deadline](../specs/runtime.md#reading-execution-state).
The duration form samples time at kernel entry when waiting is necessary.
Both forms use the same deadline queue. An expired deadline still permits
an available completion. Only the
origin can cancel a ticket. Timing out a wait leaves the request intact.

The one-based submission position and original thread ID form a ticket.
The position never wraps. An exhausted ring rejects further submissions.
Validate the 64-bit distance before narrowing it. The completion cursor
uses 32-bit modular distance because it only tracks up to 16 entries.
The origin and correlation fields carry a server token on requests
and rejected replies. On responses the same two fields carry the
original ticket. Cookies and recycled slots can repeat. A failed validation
returns the same ticket as a successful reply. A partial flush reports
backpressure even if an older completion is ready.

[Freeze the prefix](../../kernel/ipc/route.hpp) and its wait policy as
one operation. Reject an invalid producer distance, call shape or call
deadline before entering admission. Classification covers the immutable
entries in per-CPU scratch. Reuse it across retries. Individual malformed
entries still produce their own ordered errors. A failed attempt may
lose a port binding, handle generation, request, receiver or credit.
Recheck those under the new claims. Never reread the user's submissions
on fallback. Reserve completion space before accepting a request. Give
the receiver one reply token bound to the targeted process. A service restart
rebinds the endpoint, completes old requests with a peer error and invalidates
old reply tokens. Waiting times out independently of the pending request.

The sole producer may mark an unsubmitted request withdrawn. Submitting
that entry produces a cancelled response without looking up any grant.
After acceptance, cancellation enters through registers. It checks the
origin and scans only allocated credits in that thread's 16 slots. Reply,
cancellation and disconnect serialize removal of the same reservation.
The winner publishes one response. A later cancellation returns missing.
A late server reply returns denied. Drain released objects after dropping
scheduling ownership. Cancellation cannot undo server side effects.

A synchronous call is one request submitted on an idle pair. The producer
checks the ring cursors. Under both claims or ordered ownership the kernel
also checks for reserved credits and rechecks unread completions. Refusal
leaves the prefix untouched, so the producer can retract its private entry.
An accepted call waits outside the inbox receiver list. The terminal
response wakes the thread. This avoids copying unrelated arrivals into a
second queue and losing attachments when a client changes modes. A call to
the same process needs a waiting receiver to avoid a self-deadlock.

A reply token is opaque to user space. The [kernel](../../kernel/ipc/ipc.cpp)
pairs the full origin thread ID with a sequence and a local credit.
At depth 16 the credit takes four bits and the sequence has 60 bits.
Refuse exhaustion before wrap. Changing the number of processes or
threads has no effect on either word. Resolve the current thread owner
before admission and check coverage before reading a credit. Under
the claims, match the origin against the thread ID, the correlation
against the credit and the target against the replying process. Only
then read the delivery state. The origin ID never needs a second copy
inside the credit. These checks handle a late reply across thread or process
reuse and preserve the original request if any field is wrong.

A submission can also carry a reply. Successful replies publish directly
to the original caller's reserved completion. A rejected reply produces a
local event with the token and error. The submitter needs room for that
possible error. Draining a batch and waiting for more service work can
therefore share one entry. A synchronous reply remains available when the
service needs the delivery result before changing its own state.

For a uniform batch between processes, claim the server and then the
client. Use bounded attempts and release both claims before changing
address spaces or polling for new work. Both directions can make progress
while unrelated endpoints exchange batches. If the server is busy, the
sender's reserved slots also own the queued records. Receiving a request
releases its delivery slot but keeps its token active. A fallback reuses
the same frozen submissions.

Only link a receiver with completion room after draining the inbox.
While a waiter exists, a newly accepted request can go directly to its
CQ. For a uniform batch, publish a contiguous prefix per waiter in FIFO
order and detach it before selecting the next. The last wake is available
for a direct handoff. Only a remainder without a receiver can join the
inbox. This invariant survives withdrawal, out-of-order replies and
recycling credits. The sender and receiver retain their own pages.
No sender can wait for a server thread to run while holding claims.

A prefix containing several destinations or both requests and replies
can instead claim a set. Protect the caller and then each distinct peer
before committing any entry. Release all claims on conflict. Reserve
at most one peer per submission in a bounded stack array of scoped
owners. Resolve each port under the caller's protection. Recheck its
binding after extending the process set. This pins the binding through
the shared per-entry delivery loop. A reply needs both origin and server
claims even if an earlier submission named the same origin. Check the
recipient before reading the delivery link that it protects. Wake each
completed waiter with the result published. The caller's claim spans
the final block decision, including a partially accepted prefix.

A grant in a multi-destination or mixed-action prefix requires the
ordered writer. Same-port requests can use the grant transaction below.
A withdrawn submission requires only caller coverage. Ordered delivery
also handles unavailable peers, special kernel events and persistent
contention. It uses the same
per-entry results and completion credit rules.
See the [handoff ordering](0005-smp-transitions.md) for CPU ownership.

Requests to one peer may mix ordinary messages and memory grants. Under
both route claims, check the mailbox, receiver, token sequence and reply
credits before attempting a grant. Try only the banks containing source
handles. Validate generation, object kind, transfer authority, readable
access and the full requested rights. Group adjacent copies only if the
handle and rights match. Reserve enough space across idle destination
banks, starting at the sending CPU's preferred bank. No participant
blocks on a bank or allocates a page.

Finish all checks before retaining a reference, advancing a generation
or consuming a credit. A busy attempt drops its claims before retrying.
Failure falls back to ordered per-entry results, so valid neighbours of a
denied request can still succeed. After preflight, retain one reference
per grant and issue distinct handles. Keep destination banks locked
through mailbox or completion publication. An undelivered grant belongs
to the mailbox. Its reserved generation cannot be looked up or inherited.
Fork preserves the consumed generation in the child and releases the
child's copy of the slot without retaining the object. Delivery makes the
handle usable before publishing the completion cursor. Withdrawal releases
a still-reserved slot without exposing it. See the
[grant trials](../benchmarks/README.md#grant-transfer).

An ordinary process can bind one private port to its receive endpoint.
Anonymous and managed ports share a page-backed pool. Only fork passes a send-only
handle to a child. The listener cannot mint a badge or rebind a service.
Closing the listener completes pending calls and disconnects all current
senders. They pin the old slot until their last handle closes.

An event still unread when a receiver thread exits loses its grant and
the client gets `cancelled`. Use the checked consumer cursor and the
kernel's read-only event copy to identify those events. Once consumed,
a token or grant can pass to another worker in the receiving process.
A stale token cannot affect a request that reused its origin slot.

### User continuations

One [bounded user scope](../specs/runtime.md#asynchronous-scopes) may
borrow the ring pair. A suspended exchange owns its full ticket until
its terminal CQ entry. Cancellation of a child propagates to its blocked
descendants. Unrelated events go to the scope owner. A scope joins all
children before releasing borrowed buffers, the thread binding and the
stack arena. The kernel never receives a frame pointer or a continuation.
Keep the direct interface for clients with an existing batch or durable
service state. The [experiment](../benchmarks/coordination/tasks/README.md)
measures both interfaces.

## Alternatives

A generic queue of file and socket operations would require device and file
policy in the kernel. Direct, writable peer queues would make admission,
revocation and failure notification depend on a cooperating peer. A polling
kernel worker would consume a processor during idle periods.

## Consequences

A submitted request consumes one credit until it completes. Its sender
slot also provides the storage if the receiver is busy. A launch sets the
inbox budget independently of CPU count and ring depth. A thread
can supply at most one full batch at a time. Direct
delivery publishes the new completion cursor before waking a receiver
that can immediately run on another CPU. A slow receiver
can apply backpressure. One event loop owns each pair. Inline messages are
bounded. Explicit, attenuated memory grants carry larger data.
