# ADR-0022 — Use unmodified GNU Bash to test the native source interface

- **Decided on** 2027-01-02
- **Supersedes** None

## Context

Small C samples exercise a narrow subset of the native runtime. A real
shell also needs process lifetime, descriptors, terminal ownership,
interruptible waits and utility programs. The first recovery console must
remain available when those layers fail.

## Decision

Build a pinned, unmodified [GNU Bash release](https://ftp.gnu.org/gnu/bash/)
as a separate, optional user application. Start target compilation against
the [C sysroot](../specs/libc.md) immediately. Full multi-user login and
hosted C++ can proceed independently. Keep the stock compiler, native ELF
loader and xCore sysroot. Use the upstream build system inside a project
target with distinct host generators, target objects and out-of-tree
outputs. Keep xmake responsible for target dependencies and toolchain
settings.

Record configure results, object coverage, unresolved dependencies, link
results and actual KVM behavior separately. Cross checks may use verified
target facts. Never answer a test with a host result, assume support for
an unimplemented call or add an application-specific syscall. Fix general
C and POSIX facilities, exercise them independently and then repeat the
affected upstream probe. A reduced build can locate early dependencies.
The final goal includes Bash job control, Readline and ordinary utilities.

The native console remains a separately launchable recovery program.
A damaged volume, a missing account service, a stalled session or a broken
application installation must leave administrative recovery possible.
Access to that console requires its own explicit operator authority.

Keep GNU source, generated files and binaries outside tracked xCore
sources and default images. Keep GNU implementation code out of kernel,
runtime and native service code. Record source versions, signatures,
hashes, license files and complete build inputs. Review any proposed
binary distribution separately against the [GNU GPL](https://www.gnu.org/licenses/gpl-3.0.html)
and each component's terms. Include applicable notices, license texts,
corresponding source and build instructions when conveying binaries.
Readline, terminfo data and utility packages each need their own review.
The repository license does not relicense those components.

## Alternatives

A custom shell language would hide portability gaps. A permanent upstream
fork would turn every fix into a downstream maintenance obligation.
Presenting a Linux host ABI to configure would test the wrong platform.

## Consequences

Initial failures are useful dependency evidence. A successful configure
or link is insufficient for an interactive milestone. The
[application gates](../plans/users-and-shell.md) require target execution,
resource return, fault isolation and continued recovery access.
