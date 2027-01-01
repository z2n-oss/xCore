# Endpoint ownership and competing receivers

## What can progress independently

A send or reply does bounded work on the caller and the actual peers
in the frozen prefix. A process writer still excludes its own routes
for destructive operations. Disjoint endpoints can progress during that
work. Each server process owns a single incoming FIFO, a wait list of
threads with available completion credits, and one published listener.
Keep those mutations under one endpoint claim. A separate per-worker
claim would still need to arbitrate the shared head, cancellation and
a possible deadline. Waiting for a designated CPU or service to drain
an inbox would also make sender progress depend on its availability.

Each sender owns the payload page and 16 reply credits. The server
links the credit itself. A delivered request stays in the list until
its reply or cancellation, with an unread suffix for the inbox. Moving
a cursor on dequeue removes one pair of links and several remote stores.
An index by origin or slot could not replace this order on disconnect.
A reused slot can follow a newer slot in the FIFO. A supplied token
already selects its credit in constant time, and withdrawal searches
only this caller's bounded ring.

A live credit needs the correlation, cookie, submission position, origin,
target, possible queued payload and one hook. The origin's generation
is checked at directory lookup, before touching a credit. Grouped replies
must share that full ID. Removing the second ID brings the credit from
88 to 64 bytes including the hook. A stale reply with the same correlation
but a different generation still fails. See the
[ring contract](../../../adrs/0006-async-rings.md).

## Isolated changes

[Build identities](builds.csv) give the starting commit and SHA-256
prefixes. [Screening medians](screens.csv) pool nine runs per boot,
two boot orders per topology. Use the [capture workflow](../../stabilization/README.md#comparing-two-builds)
with the standard pinned KVM host and separate [lock boots](locks.csv).
All rates are completions per billion TSC ticks. Times are guest TSC
ticks. A p99 is a median of per-invocation p99s.

- `lifetime` kept the previous guest. `early` dropped a peer claim
  between delivery and publishing the local submit cursor when no wake
  remained. This shortened the route hold in eight-CPU fan-in, but added
  a decision on every uniform transfer and slowed both Echo and tmpfs
  together in all six pairs. The combined elapsed increases were 2.7%,
  2.5% and 1.5% on 2, 4 and 8 CPUs. Keep the single scope exit.
  `suffix` alone saved 256 bytes per thread and changed those elapsed
  times by −1.2%, −1.2% and −0.1%. Four-CPU single-server rate fell 5.4%
  without grants and rose 29.7% with them. Recheck both in the final mix.
- `receivers` used the same kernels in `base` and `chain` with the new
  `channels workers` guest. Each client sends four requests per turn
  for 256 timed turns to one endpoint. Each pinned worker has its own
  CQ. The client checks every returned slot and the controller joins all
  workers and counts their replies after a common barrier. `many` can
  commit a contiguous prefix per waiting worker on the claimed path.
  This removed the forced process writer whenever a second receiver
  waited. Four- and eight-CPU rates increased 84.3% and 55.8% over
  `base`. Batch p99 fell 36.6% and 35.1%. Eight-CPU process acquisitions
  fell from 40,248 to 32,296 and waiting from 190.3 to 98.6 million ticks.
- `credits` compares `many` with `compact` (no duplicated TID) and
  `aligned` (also align the array). Compact saved another 128 bytes per
  thread and recovered 3.8% and 3.0% in four- and eight-CPU grants.
  Alignment lost 18.2% on four-CPU grants and 12.1% under eight-CPU
  interference. Keep natural alignment.
- `direct` also accepts pre-submission cancellation under caller coverage.
  `dispatch` tests a single mailbox drain under that same admission.
  `drain` appends even immediately deliverable messages to the outbox
  then lets the endpoint fill available CQs. This is a lower bound on
  the copies in a queued service design. Local rates fell 6.5–8.7%,
  cross-CPU rates fell 3.4–9.4% and mixed elapsed grew 6.5–7.7%. Keep
  one direct copy for a waiting receiver, preserving all message bytes.
  Defer only the remainder. Use the same per-entry credit and grant
  transitions during ordered delivery.
- `poll` isolates the bounded wait after handing off the last local
  assignment. `noPoll` skips the poll and `feedback` doubles its CPU-local
  budget on a hit up to the existing bound, halving it on a miss down
  to one probe. Shortening the window after a miss makes the next
  arrival even harder to observe. Feedback improved two-CPU cross rate
  19% but lost 40% and 30% with four and eight CPUs. Eight-CPU shared
  relay elapsed rose 396% with feedback and 460% with no poll. Both
  improved eight-CPU worker rate by about 7%. Keep the existing bounded
  policy. Only a CPU with no local work and no pending control can poll,
  and it services translation requests while waiting. No runtime mode,
  cache, predictor or per-CPU budget was added.

## Selection and residuals

Freeze `direct` for the [ledger](../../baselines.md) as `Endpoints`.
In three paired boots per topology, one with lock profiles in addition,
[competing workers](ordinary/workers.csv) showed the following changes
against the previous kernel under the same guest. The first row is
the **single** client and receiver control.

| CPUs | Clients and receivers each | Rate change | Batch p99 change |
| ---: | ---: | ---: | ---: |
| 2 | 1 | −11.1% | +30.2% |
| 4 | 3 | +123.2% | −48.7% |
| 8 | 7 | +59.6% | −37.5% |

The thread shrank from 2,432 to 2,048 bytes. Storage still charges a page.
This changes the position of the wait hook and timer within that page.
It also moves the endpoint's pending flag onto the receiver list's line.
Check both effects separately. In the [replays](screens.csv):

- `locality` moved the entire queue behind the timer and wait links
  (`moved`). The two-CPU worker loss was already present with the
  suffix and the multi-waiter loop (`many`, −14.8%). Moving the queue
  still lost 11.1%. The [single-worker counters](single.csv) show 4,616
  to 4,620 remote wakes across the original six measured boots. At
  most four polls missed. The process lock recorded no wait. Both
  builds used the same number of process acquisitions. At this size
  the new multi-waiter transfer never runs a second iteration.
- `hint` moved the polling flag beside the rarely written listener
  (`flag`). It lost 18.3% on that control. Separately, returning directly
  after a complete prefix and saving the next pointer before unlink
  (`prefix`) lost 16.5%. Keep the existing compact loop and flag.
  `groups` repeated on host CPUs 4, 6, 0 and 2 in that order. Two-CPU
  rate changed by +4.3% for the selected kernel and p99 by +1.3%.
  Four-CPU worker rate still rose 95.3%. These runs leave a real
  single-pair risk on the original placement. Neither lock wait nor
  poll misses explain it. The same image's first two-CPU invocation
  in each ordinary boot had a p50 below 7,400 ticks, versus over
  11,000 for most later invocations. Retest with the deadline changes.
- The [channel results](ordinary/channels.csv) include an initial 1.5%
  loss on four-CPU local exchanges and a 4% loss on four-CPU grants.
  In `groups` local rate rose 1.6%. In `hint` grants gained 8%.
  The initial four-CPU [relay](ordinary/relays.csv) elapsed loss of 25%
  changed to a 9.3% gain with the identical kernel in `locality`, then
  a 12.3% loss in `hint`. [Parallel private waits](ordinary/wait_parallel.csv)
  had an eight-CPU worst-lane p99 increase of 5.2%, then 12.5% in
  `locality`. Moving the queue fixed it in that replay (−11.3%) but
  hurt other cases including two-CPU channel p99 (+20%). Do not add
  a topology policy to a path with no new word-wait operations.
- [Single-server traffic](ordinary/fanin.csv) gained 5.6% without
  grants on four CPUs. The earlier gain with grants narrowed to 1.6%.
  [Contention](ordinary/contend.csv) elapsed fell 1–3%. Eight-CPU
  [interference](ordinary/interference.csv) p99 was 10,128, down 20%
  from `Waits` and still 18.5% above the earlier best.
  [Echo plus tmpfs](ordinary/streams.csv) moved −0.2%, −1.0% and +0.7%
  against the paired control. These results are 4.6%, 1.5% and 2.2%
  above the best prior elapsed times. Preserve those references.

[Independent D](unseen/holdout_d.csv) and [F](unseen/holdout_f.csv)
vary peer relationships, grants and bursts. F gained 1.5–4.8% in rate
and 0.8–4.0% in fairness. D on six CPUs lost 2.3% in rate and 16.7%
in worst-client p99. In `mixed` the same binaries gained 2.6% in rate
and cut the worst p99 by 11.8%. [Staggered waiting](unseen/wait_stagger.csv)
improved elapsed on all three sizes, with a six-CPU p99 loss of 13.3%,
then 5% in the repeat. Changes in the tails remain visible. The
strongest reason to keep this design is removal of a forced writer
and redundant links under contention without a new predictor or queue.
