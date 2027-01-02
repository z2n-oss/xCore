"""Measure GNU Bash cross-build dependencies using a staged xCore sysroot."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tarfile
import tempfile


SOURCE = "bash-5.3"
ARCHIVE = Path(__file__).resolve().parents[1] / ".cache/upstream" / (SOURCE + ".tar.gz")
DIGEST = "0d5cd86965f869a26cf64f4b71be7b96f90a3ba8b3d74e27e8e9d9d5550f31ba"

PROFILES = {
    "default": [],
    "minimal": ["--enable-minimal-config", "--disable-nls", "--without-bash-malloc"],
}
# These configure checks otherwise inspect the build machine or assume
# facilities the target does not yet provide. Never cache positive answers.
ABSENT = dict(bash_cv_dev_fd="absent", bash_cv_dev_stdin="absent", bash_cv_mail_dir="unknown",
              ac_cv_sys_interpreter="no", gt_cv_func_printf_posix="no", gt_cv_int_divbyzero_sigfpe="no")
INTERFACES = {
    "stdlib.h": "malloc getenv strtol", "string.h": "strdup strerror",
    "time.h": "clock_gettime localtime", "stdio.h": "printf", "ctype.h": "isdigit",
    "locale.h": "setlocale", "setjmp.h": "longjmp",
    "unistd.h": "read write dup2 getcwd fork execve getpgrp pipe",
    "fcntl.h": "open", "sys/stat.h": "stat", "dirent.h": "opendir",
    "sys/wait.h": "waitpid", "signal.h": "sigaction", "termios.h": "tcgetattr", "pwd.h": "getpwuid",
}


def run(work, env, args, log, source=None):
    result = subprocess.run(args, cwd=work, env=env, text=True, input=source,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, errors="replace")
    with log.open("a") as fp:
        print("$", shlex.join(map(str, args)), file=fp)
        if source:
            print(source, file=fp)
        print(result.stdout, file=fp)
    return result


def audit_headers(work, roots):
    """Clang appends only target includes, including failed configure attempts."""
    headers = {name: set() for name in roots}
    for log in work.rglob(".xcore-includes"):
        for entry in set(log.read_text().splitlines()):
            file = (log.parent / entry).resolve()
            for name, root in roots.items():
                if file.is_relative_to(root):
                    headers[name].add(str(file.relative_to(root)))
                    break
            else:
                raise ValueError(f"unexpected target include {file}")
    if not headers["sysroot"] or not headers["clang"]:
        raise ValueError("missing target header trace")
    return {name: sorted(files) for name, files in headers.items()}


def controls(work, out, env, cc, flags, ld, libs):
    """Take each address to force a relocation. Require an actual archive definition."""
    args = [*cc, *flags, *ld, "-x", "c", "-", "-x", "none", *libs, "-o", "control.elf"]
    log = out / "controls.log"
    results = {}
    for header, names in INTERFACES.items():
        for name in names.split():
            source = (f"#include <{header}>\n"
                      "#if defined(__linux__) || __has_include(<gnu/libc-version.h>)\n"
                      "#error host target or include directory\n#endif\n"
                      f"__typeof__(&{name}) volatile address = &{name};\n"
                      "int main(void) { return address == 0; }\n")
            result = run(work, env, [*args, f"-Wl,-t,--trace-symbol={name}"], log, source)
            if not result.returncode:
                member = re.search(re.escape(libs[1]) + r"\(([^)]+)\): definition of " + name + r"$",
                                   result.stdout, re.M)
                if libs[0] not in result.stdout.splitlines() or not member:
                    raise ValueError(f"unexpected startup or symbol origin for {name}")
                info = run(work, env, ["llvm-readelf", "-hld", "control.elf"], log)
                info.check_returncode()
                if (not re.search(r"Type:\s+DYN", info.stdout) or "TLS " not in info.stdout
                        or "INTERP" in info.stdout or "NEEDED" in info.stdout):
                    raise ValueError(f"unexpected control linkage for {name}")
                status = f"libc.a({member[1]})"
            elif f"'{header}' file not found" in result.stdout:
                status = "missing header"
            elif f"use of undeclared identifier '{name}'" in result.stdout:
                status = "missing declaration"
            elif f"undefined symbol: {name}" in result.stdout:
                status = "missing symbol"
            else:
                raise ValueError(f"unexpected {name} probe failure in {log}")
            results[name] = [header, status]
    for name in ("getenv", "malloc", "strdup", "clock_gettime"):
        if not results[name][1].startswith("libc.a("):
            raise ValueError(f"missing baseline control {name}")
    # Cross configure assumes getenv can be interposed. Test this exact link policy.
    result = run(work, env, args, log, "#include <stdlib.h>\n"
                 "char *getenv(const char *key) { return (char *)key; }\n"
                 "int main(void) { return !getenv(\"\"); }\n")
    if result.returncode and "duplicate symbol: getenv" not in result.stdout:
        raise ValueError(f"unexpected getenv redefinition result in {log}")
    return results, not result.returncode


def profile(name, work, out, env, configure, roots):
    work.mkdir()
    out.mkdir()
    result = run(work, env, [*configure, *PROFILES[name]], out / "configure.log")
    shutil.copyfile(work / "config.log", out / "config.log")
    result.check_returncode()
    if "checking whether we are cross compiling... yes" not in result.stdout:
        raise ValueError("upstream configure did not select cross compilation")
    make = ["make", "-j1"]
    run(work, env, [*make, "syntax.c", "builtins/builtext.h", "bashversion"],
        out / "generators.log").check_returncode()

    # In 5.3 these host tools include config.h even during a cross build.
    # Retain the original failure, then expose upstream's own buildconf.h
    # to this one host rule. The target compiler never searches this path.
    signals = run(work, env, [*make, "signames.h"], out / "generators.log")
    if signals.returncode:
        include = work / "build-only"
        include.mkdir()
        (include / "config.h").symlink_to("../buildconf.h")
        run(work, env, [*make, f"CC_FOR_BUILD={env['CC_FOR_BUILD']} -I{include}", "signames.h"],
            out / "generators.log").check_returncode()
    if re.search(r"\bsignal_names\s*\[[^]]*\]\s*=", (work / "signames.h").read_text()):
        raise ValueError("unexpected build-machine signal values")

    # Stop at the first application failure. Probe common objects independently
    # without running the pipe-size helper on the build machine.
    app = run(work, env, [*make, "bash"], out / "application.log")
    if (work / "builtins/pipesize.h").exists():
        raise ValueError("target pipe capacity needs a verified cross-build input")
    objects = "shell.o eval.o execute_cmd.o variables.o subst.o sig.o signames.o trap.o locale.o syntax.o".split()
    sample = run(work, env, [*make, "-k", *objects], out / "objects.log")
    diagnostic = re.search(r"(?:fatal )?error: (.+)", app.stdout)
    if app.returncode and not diagnostic:
        raise ValueError(f"inspect unclassified make failure in {out}")
    headers = audit_headers(work, dict(roots, generated=work, upstream=Path(configure[1]).parent))
    if "buildconf.h" in headers["generated"]:
        raise ValueError("target consumed host buildconf.h")
    return dict(configure=PROFILES[name], raw_signames_status=signals.returncode,
                make_status=app.returncode, first_error=diagnostic[1] if diagnostic else None,
                sample_status=sample.returncode, sample_objects=objects,
                sample_built=[o for o in objects if (work / o).exists()],
                sample_missing=sorted(set(re.findall(r"'([^']+)' file not found", sample.stdout))),
                headers=headers)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path, default=ARCHIVE)
    for key in ("sysroot", "output"):
        parser.add_argument("--" + key, type=Path, required=True)
    for key in ("target", "cc", "build-cc", "cflags", "ldflags"):
        parser.add_argument("--" + key, required=True)
    opts = parser.parse_args()
    root, out = opts.sysroot.resolve(), opts.output.resolve()
    if out.is_relative_to(root):
        parser.error("keep output separate from sysroot")
    if not opts.archive.is_file():
        parser.error(f"missing {opts.archive}. See docs/benchmarks/bash-probe.md")
    out.mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix="bash-", dir=out))
    print("Recording probe in", out, flush=True)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        # Extract a fresh source tree from the exact bytes that were verified.
        # Never execute configure from an existing, mutable checkout.
        with opts.archive.open("rb") as archive:
            if sha256(archive.read()).hexdigest() != DIGEST:
                parser.error(f"checksum mismatch for {opts.archive}")
            archive.seek(0)
            with tarfile.open(fileobj=archive, mode="r:gz") as upstream:
                upstream.extractall(work, filter="data")
        src = work / SOURCE
        env = dict(PATH="/usr/bin:/bin", LC_ALL="C", TZ="UTC", CONFIG_SITE="/dev/null",
                   TMPDIR=tmp, HOME=tmp)
        build = subprocess.check_output(["sh", src / "support/config.guess"], env=env, text=True).strip()
        resource = subprocess.check_output([opts.cc, "-print-resource-dir"], env=env, text=True).strip()
        roots = dict(sysroot=root / "include", clang=Path(resource).resolve() / "include")
        cc = [opts.cc, f"--target={opts.target}", f"--sysroot={root}", "-nostdinc", "-fhosted",
              "-isystem", str(roots["clang"]), "-isystem", str(roots["sysroot"]),
              "-Werror=poison-system-directories", "-Xclang", "-sys-header-deps",
              "-Xclang", "-header-include-file", "-Xclang", ".xcore-includes"]
        libs = [str(root / "lib" / name) for name in ("crt0.o", "libc.a")]
        if (root / "lib/libclang_rt.builtins-x86_64.a").is_file():
            cc.append("-D__XC_LLVM_RUNTIMES")
            libs.append(str(root / "lib/libclang_rt.builtins-x86_64.a"))
        flags, ld = shlex.split(opts.cflags), shlex.split(opts.ldflags)
        checks, redefine = controls(work, out, env, cc, flags, ld, libs)
        control_headers = audit_headers(work, roots)
        for name, (header, status) in checks.items():
            if status.startswith("libc.a(") and header not in control_headers["sysroot"]:
                raise ValueError(f"unexpected declaration origin for {name}")
        tools = dict(CC=shlex.join(cc), CFLAGS=opts.cflags, LDFLAGS=opts.ldflags, LIBS=shlex.join(libs),
                     CC_FOR_BUILD=opts.build_cc, CFLAGS_FOR_BUILD="-O2", CPPFLAGS_FOR_BUILD="",
                     LDFLAGS_FOR_BUILD="", LIBS_FOR_BUILD="", AR="llvm-ar", NM="llvm-nm",
                     LD="ld.lld", RANLIB="llvm-ranlib", STRIP="llvm-strip")
        facts = dict(ABSENT, bash_cv_getenv_redef="yes" if redefine else "no")
        configure = ["sh", str(src / "configure"), f"--build={build}", f"--host={opts.target}",
                     "--cache-file=/dev/null"]
        versions = {tool: subprocess.check_output([tool, "--version"], env=env, text=True).splitlines()[0]
                    for tool in (opts.cc, opts.build_cc, "ld.lld", "make")}
        summary = dict(archive_sha256=DIGEST, controls=checks, headers=control_headers, tools=tools, facts=facts, versions=versions,
                       configure_sha256=sha256((src / "configure").read_bytes()).hexdigest(),
                       inputs={str(p.relative_to(root)): sha256(p.read_bytes()).hexdigest()
                               for p in sorted(root.rglob("*")) if p.is_file()},
                       configure=configure)
        for name in PROFILES:
            report = profile(name, work / name, out / name, env | tools | facts, configure, roots)
            summary[name] = report
            print(name, "make returned", report["make_status"], report["first_error"] or "linked")
        (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
        print(out / "summary.json")


if __name__ == "__main__":
    main()
