# Reducing work in IPC admission

This follows [scoped exclusion](scopes.md) and the
[design rule](../../adrs/0011-simplicity.md). Use the same thread
archive, host drivers and CPU pinning for all variants in a series.
Rates count completed RPCs per billion guest TSC ticks. Elapsed
intervals and percentiles use guest TSC ticks. Each timing boot runs
nine measured invocations after warmup.

## Destination discovery, retries and idle polling

The [first comparison](simplify/channels.csv) comprises 288 KVM boots.
Use the full scheduler writer after removing its test-only conditional
acquisition. Run two orders on two, four and eight CPUs. Measure
`contend cross grants interference fanin relays streams` and collect
separate instrumented runs of `interference` and `contend`. Use the same binaries in
both orders.

| Build | Change from the preceding build |
| --- | --- |
| fullhint | Starting point with both destination predictions |
| nocache | Remove the CPU's last sender, port and target |
| directlookup | Drop the speculative reply lookup and admit only the caller initially |
| onebudget | Bound all attempts at 32 instead of tracking 512 attempts and 32 conflicts separately |
| noagain | Make a single attempt before ordered fallback |
| immediatepark | From onebudget, skip the idle poll after IPC while preserving the word wait policy |

The send and reply paths can both extend to a peer after admission.
They must recheck membership before touching a peer object. This removes
speculative state at the price of publishing
the participant a second time for a remote owner. The one-budget kernel
saves 496 bytes of text and 512 bytes of BSS against fullhint.

| Measurement | fullhint | nocache | directlookup | onebudget | noagain | immediatepark |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Independent rate on 8 CPUs, millions | 8.53 | 8.48 | 8.29 | 8.28 | 7.87 | 4.52 |
| [Fan-in rate](simplify/fanin.csv) on 4 CPUs, millions | 1.31 | 1.19 | 1.34 | 1.33 | 0.85 | 0.70 |
| [RPC p99 during churn](simplify/interference.csv) on 4 CPUs | 8,139 | 8,155 | 11,537 | 8,206 | 10,311 | 27,338 |
| [Wake retries](simplify/relays.csv) on 8 CPUs | 10 | 12 | 16 | 15 | 144 | 8 |
| [Mixed IPC p99](simplify/contend.csv) on 4 CPUs | 37,320 | 37,547 | 37,224 | 42,967 | 40,048 | 32,828 |

A waiter can briefly lose a word bucket or endpoint to the peer
performing the other half of the exchange. Sending every loser to
a writer immediately increased eight-CPU wake p99 from 15,051 to
27,868. Retain bounded retries. Mandatory parking lost 45% of
independent throughput on eight CPUs and 74% of two-CPU fan-in.
[Boot counts](simplify/handoff.csv) showed 18,250 hits in 18,362
polls for eight-CPU independent traffic with onebudget. The mixed
tail improved with parking, so preserve this cost for the later
timer and idle study. The [previous sweep](scopes.md#polling-and-locality)
also found no single poll count that minimized both costs.

The shared word relay uses no IPC in its timed exchange. A large
movement there after changing only message handling calls for fresh
controls and code layout checks. Treat two orders as screening
evidence only.

## Copying the live message and the queued event

[252 boots](operations/channels.csv) repeat the two orders with the
same seven timing workloads. `oldhint` and `singlelimit` reuse fullhint
and onebudget. `shorter` removes the duplicate transferable check,
uses one credit test for a whole request prefix and takes the slot
only once. `inqueue`, `fixedmsg` and `fixedboth` change only the queued
event assignment, only message assignments or both on top of singlelimit.
They use Clang's fixed-size inline copy.

| Metric on 2 / 4 / 8 CPUs | singlelimit | fixedmsg | fixedboth |
| --- | --- | --- | --- |
| Independent rate in millions | 2.81 / 5.48 / 8.48 | 3.32 / 5.50 / 9.35 | 3.38 / 5.87 / 9.39 |
| [Echo with tmpfs](operations/streams.csv) in millions of ticks | 12.16 / 11.88 / 12.57 | 13.34 / 13.56 / 13.58 | 13.48 / 13.56 / 14.64 |
| [Mixed IPC p99](operations/contend.csv) | 17,049 / 39,780 / 67,006 | 20,043 / 47,497 / 68,072 | 13,520 / 64,282 / 66,958 |

Both variants with fixed message moves lost every paired service
measurement. Replacing just the copy on dequeue left service time
within 2% and did not reproduce the eight-CPU throughput gain.
[Two-CPU interleaving](operations/interference.csv) also lost 6.8%
with both message variants. This repeats the
[earlier result](scopes.md#message-delivery-under-the-endpoint-claims).
Keep the assignment independent of thread locality and queue occupancy.
Check a single general copy loop before closing this comparison.
