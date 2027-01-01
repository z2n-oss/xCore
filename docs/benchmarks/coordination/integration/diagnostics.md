# Bounded diagnostics and release footprint

The [native API](../../../specs/runtime.md#bounded-diagnostics) serves
the serial console and early kernel diagnostics. They share no mutable
buffer. Panic stops peers and emits a literal using the debug port.
A test root that executed an invalid instruction before starting the
manager produced vector 6, its IP, address zero and a complete panic
line on two KVM CPUs. Removing that change restored the kernel, boot
archive and volume byte for byte.

## Library boundary

With Clang 23.1.7 and the installed libc++ headers, compile and instantiate
the following operations using the release flags from xmake. Include
`xc/memory.hpp` first for the guest memory declarations. Check unresolved
symbols with `llvm-nm -u` before stripping.

| Available to | Headers |
| --- | --- |
| Kernel and user ELF | `expected`, `type_traits`, `cstddef` |
| User ELF only | `bit`, `span`, `charconv`, `limits`, `memory`, `optional`, `utility`, `numeric`, `tuple` |
| Neither ELF configuration | `algorithm`, `array`, `format`, `string_view`, `bitset` |

This describes the probes on this installation. Some declarations pull
in wide-character state that the bare-metal target lacks. Kernel
`-mgeneral-regs-only` also excludes headers that require floating-point
types. Keep that constraint. The kernel, diagnostic kernel, init, manager,
shell, hello and interpreter linked without unresolved symbols. The
dynamic program still imports from the sample libraries.

ELF relocation mask walks now use `std::countr_zero`. The interpreter,
worker TLS, process index and runtime use typed lifetime operations.
The manager default-constructs records it will fill and value-constructs
new checkpoint rows. It leaves inherited rows intact. The shell checks
both the error and end pointer from `std::from_chars`. KVM exercises
the actual PID range and malformed input. The [runtime contracts](../../../../tests/host/runtime.cpp)
check field rejection, signed and unsigned limits and truncated output.

## Footprint and output

The control was `d5044a5`. Compiling each field and its delivery into
every call increased shell text from 50,327 to 70,863 bytes.
Sharing conversion code, then sharing delivery and the field walk,
reduced this to 45,049. A single final string terminator brought it to 44,937. `llvm-size` counts read-only data in text.
The kernel changed from 164,734 to 166,062 bytes, hello from 4,469 to
5,193. One small program still pays for the renderer. Decimal and hex
conversion use iterative division with 20 and 16 bytes of scratch.

Clang `-fstack-usage` reports **individual frames**, excluding callers
and callees. Kernel entry rose from 24 to 248 bytes. The exceptional
CPU path uses 8 bytes for its caller, 264 for the record, 88 for
rendering and 56 for hex digits. Shell entry grew from 520 to 1,592
bytes under inlining, hello fell from 776 to 360. No recursive conversion
or shared scratch storage remains.

The [host measurements](output.csv) used Clang C++26 at `-O2`, CPU 6,
one warm-up and nine alternating paired runs of 250,000 records each.
Each iteration materialized a 304-byte buffer, exposed it to a compiler
barrier and consumed its length and a rotating byte. All checksums
matched. Median nanoseconds for a greeting, an eight-counter stats
line and a decimal plus hex pair changed from 41.3 / 321.9 / 119.8 to
31.2 / 78.3 / 40.4. These exclude terminal delivery.

The first shared renderer still expanded the integer loop repeatedly.
It added 17 pages to the archive. Keeping the conversion loop out of
line reduced that to nine extra pages. C++ symbols for literal template
arguments also occupied resident memory. Release links now discard
static symbol tables. All 42 ELF images retained identical program
headers and load bytes except section directory metadata in the ELF
header. That archive occupies 1,089,536 bytes. Appending a string now writes
its terminator once, avoiding repeated updates and a second capacity
check per character. The final archive is **1,052,672 bytes**, down
39 pages from 1,212,416. Kernel and debug symbols remain available.

[Startup observations](startup.csv) cover three alternating pairs per
topology in each of two series using [startup.py](../../../../scripts/startup.py) on pinned
host CPUs 0, 2, 4, 6, 8, 10, 1, 3. Each boot runs one warm-up and
twelve measured commands of each kind. All six selected boots retained
six processes, six threads, two regions, 29 handles, zero outstanding
requests and exactly the same free-page count from warm-up to shutdown.
The selected image had 40 and 41 more free pages after warm-up.
The table gives pooled medians of the final `confirmed` series, with
per-boot medians and maxima in the CSV.

| vCPUs | Prompt, ms | Hello, µs | Dynamic, µs |
| ---: | ---: | ---: | ---: |
| 2 | 489.7 → 490.2 | 546.6 → 548.8 | 746.3 → 756.9 |
| 8 | 550.5 → 554.0 | 578.4 → 574.6 | 756.1 → 747.2 |

Use the [earlier launch study](../launch/README.md) for loader and
manager effects. The small startup differences here provide a regression
check. They do not establish a general speedup.
