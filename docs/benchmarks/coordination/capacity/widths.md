# Field widths and bounded CPU sets

Size a field for what it identifies. Check the complete incoming value
before converting to the storage type. Count IDs separately from storing
one ID. A smaller member only saves space if the record layout or the
number of records per page changes.

## CPU identifiers

The [logical ID](../../../../include/xc/base.hpp) is 16 bits. Every value
is usable. Counts can reach 65,536. Platform discovery and syscall
arguments use wider arithmetic until validation. The current xAPIC
backend has physical destinations 0 through 254 and reserves 255 for
broadcast. The software limit is independent of that backend.

The [wait snapshot](../../../../kernel/task/wait.hpp) publishes a CPU ID,
an armed bit, an address bucket and a reason together in 32 bits.
Leaving the armed bit clear makes the owner irrelevant. In particular,
CPU 65,535 can arm a deadline. The original narrow draft truncated
bucket 256. The subsequent 64-bit record preserved the bucket at the
cost of a 32-bit CPU field. Both are superseded.

[Affinity](../../../../kernel/task/affinity.hpp) and
[shootdown](../../../../kernel/vm/tlb.hpp) share
[directly indexed words](../../../../kernel/vm/cpu_words.hpp).
Their synchronization remains separate. A single word covers 64 CPUs.
Larger online sets allocate one tail from a slab. The tail carries a
short prefix followed by page references. The 16-bit ID range needs at
most 1,024 words. There are at most two spill pages for affinity or
four for paired residency and acknowledgement words. The hot lookup
has no growth, chain traversal or allocation. Unpublished drafts own
all allocations until complete.

[Host checks](../../../../tests/host/shootdown.cpp) cover the full
software ID range. The [allocation fixture](../../../../tests/host/ownership.cpp)
exhausts each allocation point for a root at 65, 128, 255, 256, 257 and
65,536 processors. The first four cases need a root and a slab frame
when starting with empty pools. The last two require three and six
frames respectively. The 65-CPU KVM check crosses the physical word
boundary. These are separate tests of representability and execution.

## Measured layout

Clang x86-64, sizes in bytes. The starting point is `5b434c1`.
Compare with `e88dc78` and the follow-up compact area layout.

| Record | Start | Revised | Reason |
| --- | ---: | ---: | --- |
| Stored thread CPU ID | 4 | 2 | Separate logical ID and count |
| Wait snapshot | 8 | 4 | Independent armed bit |
| Thread | 2,368 | 2,368 | Keep full affinity in the first line and derive the stack base from the ring layout |
| VM area | 120 | 112 | Three permission bits fit in a byte for each of current and maximum rights |
| VM areas per slab | 33 | 36 | Same 4 KiB page and slab header |
| Retirement | 592 | 584 | Keep the two flags adjacent |
| Process startup record | 352 | 344 | Put the FSGSBASE flag beside the image index |
| Supervisor instance | 128 | 120 | Place the retry counter beside the exit code |

The supervisor initializes defaults on class records. Its deadline tree
and reverse edges receive their final values directly, avoiding a
clearing pass over those scalar columns.

## Values that still need their range

- The current direct map spans 126.5 TiB. A 4 KiB physical frame number
  needs 35 bits. Frame addresses and virtual ranges remain 64-bit.
- Reference counts track mappings. One process can repeatedly snapshot
  the same page. A 128 TiB user address space alone spans up to 2³⁵
  pages. Shrinking the frame counter to 32 bits would need a checked
  reference policy and transactional refusal. The current 64-bit
  counter costs 2 GiB of metadata per TiB of usable RAM. Sparse holes
  have no counters backed by RAM.
- Task and capability generations must survive reuse. A reply carries
  a full thread identity and its own sequence. Numeric lifetime and
  the number of simultaneous live objects are independent.
- The service graph can contain more than 65,536 records in a boot
  image. Graph offsets and indices remain 32-bit. Truncating a
  millisecond deadline to 32 bits would wrap in less than 50 days.
- A frame band's owner belongs to the allocator. The band occupies a
  cache line for isolation. Narrowing that field alone saves no space.
  The same applies to child tree heights and the service slab cursor.
