"""Check native C and C++ headers and imports with the xmake sample flags."""

import json
from pathlib import Path
import shlex
import subprocess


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
    headers = sorted(p.relative_to(include) for p in include.rglob("*.h"))
    expected = sorted(p.relative_to("libc/include") for p in Path("libc/include").rglob("*.h"))
    if headers != expected:
        raise ValueError(f"missing or stale headers in {include}")
    for name in headers:
        if (include / name).read_bytes() != (Path("libc/include") / name).read_bytes():
            raise ValueError(f"stale header {name}")
        if name.parts[0] == "xc":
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
            if language == "c++" and "/include/c++/v1/" in path.as_posix():
                continue
            raise ValueError(f"unexpected {language} dependency {path}")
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
