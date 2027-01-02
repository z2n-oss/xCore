# Bounded formatting costs

The [native API](../../../specs/diagnostics.md) compiles a field plan
from a checked literal. Each field carries one argument word. One
ordinary function renders all plans and output sizes. Only the digit
radix specializes the conversion loop, so division has a constant divisor.

## Release comparison

The control is `c45e23c`. Both sides use the same xmake release settings
and Clang 23.1.7. F2 measures formatting before severity filtering.
`llvm-size -A` reports the linked sections in bytes.

| Image | Code, control → F2 | Read-only data, control → F2 |
| --- | ---: | ---: |
| Kernel | 159,092 → 160,436 | 6,970 → 6,658 |
| Shell | 40,543 → 37,855 | 4,394 → 3,008 |
| Hello | 5,023 → 6,735 | 170 → 137 |
| Channels | 38,031 → 39,055 | 2,059 → 2,067 |

The archive shrank from 1,052,672 to 1,024,000 bytes. Small clients
still pay for the richer conversion and padding code. Shell entry went
from 1,592 to 520 bytes of stack and hello entry from 360 to 472.
The trap reporter's caller, log record and renderer went from 8, 264
and 88 bytes to 120, 280 and 168. These are individual Clang
`-fstack-usage` frames. The checked plan now occupies caller storage,
and the renderer can hold 64 binary digits plus a sign and prefix.

Use the exact xmake compile lines with `-ftime-trace -ftime-trace-granularity=0`.
Count distinct class and function instantiation names for text owners,
writers, formats, conversion helpers and output wrappers. Count matching
defined text and weak functions with `llvm-nm -CS` on the individual
objects. Time three separate compiles without tracing and take the median.

| Translation unit | Instantiations | Emitted functions | Compile, ms |
| --- | ---: | ---: | ---: |
| Kernel entry | 16 → 16 | 3 → 2 | 99 → 111 |
| Trap | 16 → 16 | 4 → 3 | 142 → 155 |
| Shell | 105 → 92 | 7 → 8 | 652 → 627 |
| Hello | 23 → 21 | 4 → 3 | 88 → 98 |
| Channels | 22 → 17 | 4 → 5 | 425 → 433 |

Counts include compile-time checks. The first implementation instantiated
the parser wrapper again per literal extent. Sharing the argument kind
array and calling the common parser directly took shell from 115 to 92
matching instantiations. All three boot artifacts remained byte-identical.

## Output cost

The [host records](formatting.csv) repeat the [previous study](diagnostics.md)
on CPU 6. Alternate order for ten rounds and discard the first.
Each row measures 250,000 materialized 304-byte records with a compiler
barrier and consumption of the length and a rotating byte. All checksums
matched. Values are median nanoseconds per record before terminal I/O.

| Record | Earlier best | Control | First pass | F2 |
| --- | ---: | ---: | ---: | ---: |
| Greeting | 31.2 | 31.7 | 42.4 | 36.0 |
| Eight counters | 78.3 | 78.5 | 113.4 | 86.7 |
| Decimal and hex | 40.4 | 40.4 | 53.1 | 42.9 |

The first pass copied signs separately and always ran the padding code.
Placing prefixes next to digits, exposing constant-radix loops to the
renderer and sharing a counted write across all field types recovered
most of the cost. A variant that separately updated the cursor after
each nonempty append raised the counter record from 86.5 to 94.8 ns.
We kept the simpler writer. The remaining differences include preparing
field records on the stack and handling an arbitrary destination extent.
A second dedicated formatter would duplicate validation and rendering.
The small absolute cost is confined to formatting.

The [runtime contracts](../../../../tests/host/runtime.cpp) exercise
copying, terminators, truncation and comparison with hosted
`std::format`. A separate ASan and UBSan comparison covered 1,538
output extents including sign, radix, fill, alignment and precision.

## Severity and emergency output

F3 initially selected the severity label inside each specialized
wrapper. That left disabled labels in the kernel and raised combined
code and read-only bytes to 171,358. Selecting the label during
constant evaluation and sharing the record terminator and overflow
handling brought the release default to 168,776. Clang's analyzer
flagged a null argument pointer on the zero-argument path even though
the final field always stopped the loop. Sharing literal output directly
removed that state. The final kernel is **168,960** bytes by default
and **163,488** with logging disabled. The shell is 41,199 bytes.
The two log settings produce byte-identical archives of 1,024,000 bytes.

The [final host series](formatting.csv) repeats the same three records
after sharing literal output. Its `literal` rows give medians of
36.2, 91.1 and 39.4 ns. The helper inlines in the field walk. The
counter record remains about 13 ns above the historical control. No
counter-specific conversion was added.

An isolated Clang probe used the kernel flags with all seven thresholds,
at both `-O0` and `-O2`. Object bytes and `llvm-nm` showed no disabled
message literals, side-effect calls or sink references when all probe
records were discarded. Clang still instantiated the format types and
constructors for type checking. The discarded code emitted no record or
render functions. The host contracts exercised the actual sink, argument
counts, overflow and return from Fatal.

Two-vCPU KVM boots checked the independent
[test root marker](../../../../tests/qemu/construction.cpp) at the debug
default and with logging off. The latter configuration also passed
the volume test, including serial driver recovery and a message split
immediately after the greeting argument. Both ordinary boot logs were
empty. The four-vCPU lock profile retained its explicit snapshot report.
The high-memory test inspects the physical root diagnostic only when
Info is enabled. Its memory, frame and fork checks always run.

In separate local test images an invalid instruction at root entry
produced a Fatal record with vector 6 in debug and the raw emergency
line in both modes. With logging off the only output was
`PANIC: initial task stopped`. Removing the injection restored the
kernel, boot archive and volume byte for byte in both configurations.
