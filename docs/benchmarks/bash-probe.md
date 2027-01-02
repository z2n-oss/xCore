# GNU Bash 5.3 cross-build probe

On 2027-01-02, both upstream configurations completed configure against
the Release sysroot from xCore `15953db`. Neither compiled the complete
application. There was no Bash link or guest run. The
[application plan](../plans/users-and-shell.md) tracks the runtime gates.

## Original build results

| Profile | First failing target input | First absent header | Sample objects built |
| --- | --- | --- | --- |
| Upstream defaults | `lib/intl/bindtextdom.c` through generated `libgnuintl.h` | `locale.h` | 1 of 10 |
| Reduced | `shell.c` through `include/posixstat.h` | `sys/stat.h` | 1 of 10 |

Each build ran `make -j1 bash` to its first error. An independent
`make -j1 -k` sampled shell, eval, execute_cmd, variables, subst, sig,
signames, trap, locale and syntax. Only `syntax.o`, a generated data
table, compiled. The sample exposed missing `stdio.h` on both paths.
The default internationalization library also needed `assert.h` and
`ctype.h`. The sample measures those explicit targets only.

## Native interface checks

For each interface the [probe](../../scripts/bash_probe.py) took the
declared function's address and required a relocation. LLD traced the
definition to the named member of the staged `libc.a`. All five linked
controls used `crt0.o` and were static PIEs with TLS and no interpreter
or shared library dependency. These are link checks only.

| Result | Interfaces |
| --- | --- |
| `allocation.cpp.o` | malloc |
| `process.cpp.o` | getenv |
| `string.cpp.o` | strdup, strerror |
| `time.cpp.o` | clock_gettime |
| Missing declaration in an existing header | strtol, localtime, read, write, dup2, getcwd, fork, execve, getpgrp, pipe |
| Missing header | printf, isdigit, setlocale, longjmp, open, stat, opendir, waitpid, sigaction, tcgetattr, getpwuid |

## Integrated C library

A second run on the same date used `dab7a2c`. The offline C sysroot
and [LLVM-enabled sysroot](../specs/libc.md#hosted-c26) produced identical
controls, cross-build facts, target header sets and application results.
The application can make progress independently of hosted C++.

| Profile | First failing target input | First absent header | Sample objects built |
| --- | --- | --- | --- |
| Upstream defaults | `lib/intl/loadmsgcat.c` | `sys/stat.h` | 1 of 10 |
| Reduced | `shell.c` through `include/posixstat.h` | `sys/stat.h` | 1 of 10 |

Both configure steps and host generators completed. Only `syntax.o`
compiled in the sample. Both profiles reported missing `signal.h`
and `sys/stat.h`. **15 of 26 controls linked**, up from five. Each
new definition came from the target archive.

| Archive member | Additional controls |
| --- | --- |
| `calendar.cpp.o`, `locale.cpp.o` | localtime, setlocale |
| `integer.cpp.o`, `ctype.cpp.o` | strtol, isdigit |
| `jump.S.o`, `printf.cpp.o` | longjmp, printf |
| `files.cpp.o`, `table.cpp.o` | open, read, write, dup2 |

The remaining eleven checks are getcwd, fork, execve, getpgrp, pipe,
stat, opendir, waitpid, sigaction, tcgetattr and getpwuid. A configure
macro can describe an upstream replacement. For instance, Bash defines
`HAVE_GETCWD` even though `ac_cv_func_getcwd=no` and the target declaration
is absent. Require real directory, metadata, process, signal and terminal
semantics. Do not count a header alone as progress.

## Root volume and local accounts

The next sysroot supplied real file metadata and user lookup. Both
profiles passed configure. **17 of 26 controls linked**. The new
definitions came from `files.cpp.o` for `stat` and `identity.cpp.o`
for `getpwuid`. Both interfaces also ran under KVM in the root fixture.

The first default build reached `lib/intl/localealias.c`. It requested
extensions and included `string.h`. Our declaration for `strcasecmp`
was visible only through `strings.h`. The sysroot now includes those
declarations when the application requests GNU, BSD or default extensions.
After that change, both configurations reached `signal.h`. The default
build needed it in `lib/intl/dcigettext.c`, the reduced build in `shell.c`.
Only `syntax.o` built among the ten sampled targets. Neither configuration
linked a shell. The remaining control gaps are `getcwd`, `fork`, `execve`,
`getpgrp`, `pipe`, `opendir`, `waitpid`, `sigaction` and `tcgetattr`.

## Reproduction and isolation

Run the probe explicitly on an x86-64 Linux host with Clang, LLVM,
GNU Make, standard build utilities and Python 3.12 or newer. Supply
the [release archive](https://ftp.gnu.org/gnu/bash/bash-5.3.tar.gz) at
`.cache/upstream/bash-5.3.tar.gz` or pass an existing file with
`XCORE_BASH_ARCHIVE=/path/to/bash-5.3.tar.gz xmake run bash-probe`.

```sh
xmake f -m release
xmake build sysroot
xmake run bash-probe
```

The probe verifies SHA-256
`0d5cd86965f869a26cf64f4b71be7b96f90a3ba8b3d74e27e8e9d9d5550f31ba`
before extracting a temporary copy. At pinning time `gpgv` verified the
[detached signature](https://ftp.gnu.org/gnu/bash/bash-5.3.tar.gz.sig)
with key `7C0135FB088AAF6C66C650B9BB5869F064EA74AB` from the
[GNU keyring](https://ftp.gnu.org/gnu/gnu-keyring.gpg). The release
contains its own COPYING file and GPL-3.0-or-later notices. No GNU
implementation files or binaries enter the repository, runtime or
boot images. The command runs upstream build scripts locally. Logs
and a machine-readable summary go to `build/release/ports/bash-*/`.
A successful **probe** reports understood dependency failures as data.
Read each profile's `make_status` to determine whether it linked.

Use the verified, unmodified GNU Bash 5.3 release from
[ADR-0022](../adrs/0022-applications.md). The recorded tool versions were
Clang and LLD 23.1.7 and GNU Make 4.4.1. Both out-of-tree builds used
`--build=x86_64-pc-linux-gnu --host=x86_64-unknown-none-elf --cache-file=/dev/null`.
The reduced build added only
`--enable-minimal-config --disable-nls --without-bash-malloc`.

The target used GNU C17 at `-O0 -fno-builtin` so a probe could not
optimize away a missing library symbol. The driver used `-nostdinc`,
the Clang resource headers and the staged sysroot. Each configuration
read seven distinct sysroot headers and 25 Clang headers. All remaining
target includes resolved to upstream files or the profile's generated
headers. Injected host include paths and build flags in the invoking
environment left those results unchanged.

Native Clang built mksyntax, mkbuiltins and bashversion. In 5.3,
mksignames first reads target `config.h` and its fallback types collide
with the build machine's headers. A second invocation used upstream's
generated `buildconf.h` under that include name for this host rule only.
The cross-generated signal header contained declarations only. Bash's
pipe capacity helper would measure the host. The probe stops if it
reaches that step. Future builds need a verified target capacity.

The script records negative cross-build facts for device paths, mail,
script interpretation, POSIX printf and arithmetic signals. A separate
link demonstrated that replacing `getenv` collides with the startup
archive member. The build disabled Bash's optional interposition.
Each run saves its exact compiler and configure arguments, input digests,
header paths and results in `summary.json`, with full configure, control
and make logs in the same local result directory. Expanded build trees
are temporary.
