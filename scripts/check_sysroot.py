"""Check native C and C++ headers and imports with the xmake sample flags."""

import json
from pathlib import Path
import shlex
import subprocess

import llvm_sources


def output(*cmd, source=None):
    return subprocess.check_output(cmd, text=True, input=source)


def check_headers(row, language):
    args = row["arguments"]
    root = Path(next(a.split("=", 1)[1] for a in args if a.startswith("--sysroot=")))
    # A consumer of the staged library has no checkout include directory.
    flags = [a for a in args[:args.index("-o")] if a not in ("-Iinclude", "-c")]
    flags += ["-x", language, "-"]
    include = (root / "include").resolve()
    resource = Path(output(flags[0], "-print-resource-dir").strip()).resolve() / "include"
    hosted = "-D__XC_LLVM_RUNTIMES" in args
    native = Path("libc/include")
    expected = {p.relative_to(native): p for p in native.rglob("*.h")}
    if hosted:
        llvm = llvm_sources.CACHE / llvm_sources.TREE
        unwind = llvm / "libunwind/include"
        expected.update((p.relative_to(unwind), p) for p in unwind.glob("*.h"))
        for source in [*Path("libc/cxx").glob("*"), *(llvm / "libcxxabi/include").glob("*.h")]:
            if (include / "c++/v1" / source.name).read_bytes() != source.read_bytes():
                raise ValueError(f"stale C++ configuration {source.name}")
    staged = {p.relative_to(include) for p in include.rglob("*.h")
              if not (hosted and p.is_relative_to(include / "c++"))}
    if staged != expected.keys():
        raise ValueError(f"missing or stale headers in {include}: {staged ^ expected.keys()}")
    for name, source_path in sorted(expected.items()):
        if (include / name).read_bytes() != source_path.read_bytes():
            raise ValueError(f"stale header {name}")
        if name.parts[0] == "xc" or not source_path.is_relative_to(native):
            continue
        source = f"#include <{name}>\n"
        output(*flags, "-fsyntax-only", source=source)
        deps = output(*flags, "-M", "-MT", "probe", source=source)
        files = [Path(p) for p in shlex.split(deps.replace("\\\n", " "))[1:] if p != "-"]
        if include / name not in (p.resolve() for p in files):
            raise ValueError(f"{language} bypassed {name}")
        for path in files:
            resolved = path.resolve()
            if resolved.is_relative_to(include) or resolved.is_relative_to(resource):
                continue
            if not hosted and language == "c++" and "/include/c++/v1/" in path.as_posix():
                continue
            raise ValueError(f"unexpected {language} dependency {path}")
    # Extension profiles also expose the BSD declarations via string.h.
    for feature in ("_DEFAULT_SOURCE", "_GNU_SOURCE", "_BSD_SOURCE"):
        output(*flags, "-fsyntax-only", f"-D{feature}=1", source=(
            "#include <string.h>\n"
            "int compare(const char *a, const char *b) {\n"
            "    return strcasecmp(a, b) + strncasecmp(a, b, 2);\n"
            "}\n"))
    return root


def main():
    rows = {r["file"]: r for r in json.loads(Path("build/compile_commands.json").read_bytes())}
    for source, language, program in (("main.c", "c", "cmain"), ("main.cpp", "c++", "cppmain")):
        row = rows["tests/libc/" + source]
        root = check_headers(row, language)
        library = root / "lib/libc.a"
        startup = root / "lib/crt0.o"
        symbols = output("llvm-nm", "-C", "--defined-only", library)
        entry = output("llvm-nm", "-C", "--defined-only", startup)
        if (symbols.count(" T _start\n") != 1 or " T app_main(" in symbols
                or entry.count(" T app_main(") != 1):
            raise ValueError("missing or duplicate startup object")
        image = root.parent / (program + ".elf")
        info = output("llvm-readelf", "-l", "-d", image)
        if "INTERP" in info or "NEEDED" in info or "TLS " not in info:
            raise ValueError(f"unexpected linkage or missing TLS for {image}")
        print(f"{program} passed header isolation and ELF checks")


if __name__ == "__main__":
    main()
