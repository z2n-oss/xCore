# Checked formatting and output

## Writing into a buffer

Include [`xc/format.hpp`](../../include/xc/format.hpp) in native C++.
Give the formatter a literal and pass runtime text as data.

```cpp
auto label = xc::format("worker {} at {:#x}", 7, xc::u64{4096});
char storage[64];
xc::TextWriter out(storage);
xc::format_to(out, "[{:>4}] {}", 12, label.c_str());
if (!out.truncated())
    consume(out.c_str(), out.size());
```

The second call builds `[  12] worker 7 at 0x1000`.
`format` returns a `Text<256>`. Use `format_to` for a specific extent.
It appends to an existing writer or `Text<N>` and returns the writer by
reference. A [text owner](../../include/xc/text.hpp) stores its bytes.
Copies own their data. A writer borrows a writable array or a pointer and
size for its lifetime. Do not keep a writer after its storage goes away.

The extent counts the final zero. A nonempty buffer always has one, even
after overflow. An empty buffer accepts an empty result. `size()` counts
payload bytes, including embedded zeros. Overflow keeps the prefix and
sets `truncated()` until `clear()`. Check this flag before forwarding a
complete record. Use `append(data, count)` for arbitrary bytes.

## Field reference

Each field consumes one argument in order. Escape braces with `{{` and
`}}`. A field can be empty or contain a colon followed by optional fill
and alignment, sign, `#`, `0`, width, string precision and type, in that
order. Each width and precision counts bytes.

| Argument | Default | Other forms |
| --- | --- | --- |
| Integer through 64 bits | Decimal | `d`, `b`, `B`, `o`, `x`, `X` |
| Plain `char` | One byte | `c` or an integer form |
| `bool` | `true` or `false` | `s` or an integer form |
| C string | Up to its first zero | `s`, `{:.4s}` for up to four bytes |
| `void *`, `const void *`, `nullptr` | Hex with prefix | `p` or `P` |

- `{:*^8}` centers with asterisk fill. `<` aligns left and `>` aligns right.
  Text defaults to left alignment and numbers to right alignment.
- `{:+#08x}` gives `-0x0002a` for `-42`. A space sign leaves a blank for
  nonnegative numbers. `#` adds a radix prefix. Zero padding follows
  the sign and prefix. Explicit alignment overrides zero padding.
- A null C string renders as `(null)`. Cast object addresses to
  `const void *` to print a pointer.
- Literal length and width are limited to 65,535 bytes. The largest
  explicit precision is 65,534. The checker rejects unsupported field
  types, argument counts, braces and sizes during compilation.

The freestanding renderer handles bytes and integers without allocating.
Use standard C++ formatting in hosted programs once available for dynamic
widths, indexed arguments, floating point, locale and Unicode formatting.

## Sending output

Include [`client/console.hpp`](../../user/client/console.hpp) in a user
program with terminal access. `services::print` and `services::println`
accept the same checked fields or an existing writer. Both return
`xc::Status`. The latter adds a newline. The terminal client reports
transfer failures, which can occur after a prefix was already sent.

```cpp
auto status = services::println("task {} returned {}", pid, result);
```

The formatted overloads reserve two terminal messages including space
for a newline. Both reject a truncated record with `Status::too_large`.
`println` also reports the error to the terminal. Use `print_bytes` with
an explicit length to stream longer output. The serial contract exercises
a greeting that crosses the message boundary.

## Choosing a log level and destination

Include [`xc/log.hpp`](../../include/xc/log.hpp) and pass an output
function that consumes a `const xc::TextWriter &` synchronously.
The record includes a level label and a final newline. In user mode
the terminal client is one possible destination.

```cpp
XC_LOG(Warning, services::print, "retrying request {}", sequence);
```

The kernel sends ordinary diagnostics to
[`debugcon`](../../kernel/diag/print.hpp). A record has 192 bytes of local
storage. On overflow it keeps the severity and reports
`log record too long`. Destinations must consume the bytes before
returning. The macro discards the destination result. Use `print` or
`println` directly when delivery errors matter.

Choose the minimum severity with xmake. The allowed values in increasing
order are `Verbose`, `Debug`, `Info`, `Warning`, `Error`, `Fatal` and `Off`.
Use `default` to restore `Verbose` in debug builds and `Info` in release
builds.

```sh
xmake f -m release --log_level=Warning
xmake
xmake f -m release --log_level=default
```

A discarded statement never evaluates its destination or arguments.
Keep the expressions valid in every configuration. The compiler can
still check their types and format strings. `Fatal` writes a record and
returns. `Off` disables every ordinary log. Shell output, explicit
profiling data and [panic](../../kernel/arch/x86_64/log.cpp) stay
available. Panic stops peer CPUs, writes a raw reason to the debug port
and halts. It needs no formatter, allocator, lock or online driver.

See the [formatting measurements](../benchmarks/coordination/integration/formatting.md)
and [specialization decision](../adrs/0013-cpp-boundaries.md).
