# Formatting, streams and conversions in native C

Use the [xCore sysroot](libc.md) for the declarations below. All three
interfaces work in the C locale. They use the calling thread's `errno`.
The [C++ diagnostics guide](diagnostics.md) covers the native checked
format syntax used by the kernel and services.

## Integer input

[`<stdlib.h>`](../../libc/include/stdlib.h) provides the `strtol`,
`strtoul`, `strtoll` and `strtoull` families and decimal `atoi`, `atol`
and `atoll`. [`<inttypes.h>`](../../libc/include/inttypes.h) adds
`strtoimax`, `strtoumax`, `imaxabs`, `imaxdiv` and the `PRI` format macros.
[`<ctype.h>`](../../libc/include/ctype.h) classifies ASCII and converts
case. Pass `EOF` or an unsigned byte to its functions.

Use an end pointer when a conversion must consume the whole string.

```c
errno = 0;
char *end;
long value = strtol(text, &end, 0);
if (errno || end == text || *end)
    return 1;
```

- Base zero selects decimal, leading-zero octal, hexadecimal (`0x`) or
  C23 binary (`0b`). Explicit bases from 2 through 36 are valid. A prefix
  needs a following digit. Parsing `0x!` in base zero stops at the `x`.
- No digits leaves the end pointer at the original input. An invalid base
  also sets `EINVAL`. Overflow sets `ERANGE`, saturates the result and
  advances the end pointer past all valid digits.

## Formatted output

[`<stdio.h>`](../../libc/include/stdio.h) declares `printf`, `fprintf`,
`snprintf`, `sprintf` and their `v` variants. A successful `snprintf`
returns the byte count required before the terminating zero. A zero
capacity accepts a null destination. For positive capacity, a return
value greater than or equal to the capacity indicates truncation.
Check for a negative return before comparing with an unsigned size.

Supported conversions are `d i u o x X b B c s p n` and `%%`. Width and
precision accept decimal digits or `*`. Integer lengths include `hh h l
ll j z t`. The flags are `-`, `+`, space, `#` and `0`. A result beyond
`INT_MAX` fails with `EOVERFLOW`. Unsupported conversions fail with
`ENOTSUP`. Formatting into memory uses no file descriptor. Stream output
batches small pieces within one call.

### Optional floating-point support

The [LLVM sysroot](libc.md#hosted-c26) adds `strtof`, `strtod`, `strtold`,
`atof`, and the floating environment in [fenv.h](../../libc/include/fenv.h).
The C formatter supports `%f`, `%F` and the `l` and `L` modifiers.
It rounds using the calling thread's environment and emits digits
beyond the exact representation as a counted run of zeros.
Large x87 conversions use about 21 KiB of stack in a release build.
The ordinary integer path does not reserve that frame. Exponent and
hexadecimal output, wide I/O and a complete libm remain open.
The C long double conversion is independent of the selected upstream
C++ library's narrower long double `to_chars` path.

## Streams

`fopen` accepts `r`, `w` and `a` with optional `b` and `+`. Use `x`
with `w` for exclusive creation. `fdopen` transfers ownership to the
stream on success. Its `w` mode leaves existing data intact. `fileno`
returns a borrowed descriptor. Stop concurrent access before closing
the stream with `fclose`.

- Operations on one stream share its lock. `fread` and `fwrite` count
  complete objects. Use `ferror` and `feof` to distinguish a read
  failure from end of file. `clearerr` resets both indicators.
- Small reads use read-ahead. `ungetc` supports one pending byte.
  `ftell` accounts for unread bytes. `fflush` on a seekable input
  stream repositions its descriptor to the logical stream offset.
- Output reaches the descriptor before the call returns. `fflush(NULL)`
  has no pending output to deliver. Durability depends on the backing
  file service and its synchronization operations.

## Calendar time

[`<time.h>`](../../libc/include/time.h) converts signed Unix seconds
using the proleptic Gregorian calendar. Local time is UTC with no DST
or timezone database. Calendar conversion works before the epoch and
requires no running clock service.

- `gmtime` and `localtime` share one per-thread `struct tm`. `asctime`
  and `ctime` share a per-thread string. Use the `_r` variants for
  caller-owned storage. `asctime_r` and `ctime_r` require 26 bytes.
- `timegm` and `mktime` normalize month, day and time fields in place.
  Set `errno` to zero first. The value `(time_t)-1` is a valid instant
  one second before the epoch. A year outside the range of `tm_year`
  fails with `EOVERFLOW`.
- `strftime` supports the standard C locale directives, including ISO
  week numbers, and `%s` for Unix seconds. `%z` and `%Z` produce
  `+0000` and `UTC` for a known zone. A result that does not fit,
  including the terminator, returns zero.

See the native checks for [integers](../../tests/libc/convert.c),
[streams](../../tests/libc/stdio.c) and [calendar time](../../tests/libc/calendar.c).
