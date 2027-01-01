"""Check local source links and the dependency direction of xCore headers."""

import argparse
from graphlib import CycleError, TopologicalSorter
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)
LINK = re.compile(r'\]\(([^ )\n]+)\)')


def dependencies(source: Path, errors: list[str]) -> set[Path]:
    result = set()
    for delimiter, name in INCLUDE.findall((ROOT / source).read_text()):
        if delimiter == "<" and not name.startswith("xc/"):
            continue
        roots = [Path("include")]
        if delimiter == '"':
            roots = [source.parent, Path(source.parts[0]), *roots]
        for root in roots:
            candidate = ROOT / root / name
            if candidate.is_file():
                result.add(candidate.resolve().relative_to(ROOT))
                break
        else:
            errors.append(f"{source} includes missing {name}")
    return result


def check_headers(errors: list[str]) -> int:
    headers = sorted(p.relative_to(ROOT) for tree in ("kernel", "include", "user")
                     for p in (ROOT / tree).rglob("*.hpp"))
    clients = [p.relative_to(ROOT) for tree in ("kernel", "user")
               for p in (ROOT / tree).rglob("*.cpp")]
    graph = {path: dependencies(path, errors) for path in headers + clients}
    try:
        order = list(TopologicalSorter(graph).static_order())
    except CycleError as error:
        errors.append("Header cycle through " + " -> ".join(map(str, error.args[1])))
        return len(graph)

    owners = {Path("kernel/task/process.hpp"), Path("kernel/task/thread.hpp")}
    transitive = {}
    for source in order:
        deps = graph.get(source, set())
        transitive[source] = deps.union(*(transitive[parent] for parent in deps))
        for dependency in sorted(transitive[source]):
            tree, target = source.parts[0], dependency.parts[0]
            origin, dest = source.parts[:2], dependency.parts[:2]
            if tree != target and target != "include":
                errors.append(f"{source} depends on private {dependency}")
            if (tree == "kernel" and source.suffix == ".hpp"
                    and source.parts[1] in ("cap", "device", "ipc") and dependency in owners):
                errors.append(f"{source} needs a complete task owner via {dependency}")
            if (tree == "user" and source.parts[1] not in ("bench", "tests")
                    and dest in (("user", "bench"), ("user", "tests"))):
                errors.append(f"{source} depends on test code {dependency}")
            if origin in (("user", "client"), ("user", "protocol")):
                if dest in (("user", "services"), ("user", "supervisor"), ("user", "shell")):
                    errors.append(f"{source} depends on implementation {dependency}")
            if origin == ("user", "protocol") and dest == ("user", "client"):
                errors.append(f"{source} depends on client {dependency}")
            if (tree == "user" and source.parts[1] in ("shell", "bench", "demo", "tests")
                    and dest in (("user", "services"), ("user", "supervisor"))):
                errors.append(f"{source} depends on implementation {dependency}")
    return len(headers)


def check_links(errors: list[str]) -> int:
    count = 0
    for doc in sorted([*ROOT.glob("*.md"), *(ROOT / "docs").rglob("*.md")]):
        for link in LINK.findall(doc.read_text()):
            path = link.partition("#")[0]
            if not path or "://" in path or path.startswith("mailto:"):
                continue
            count += 1
            if not (doc.parent / path).exists():
                errors.append(f"{doc.relative_to(ROOT)} links to missing {link}")
    return count


def compile_headers() -> None:
    # Give each header its own translation unit and its target's search paths.
    common = [
        "clang++", "--target=x86_64-unknown-none-elf", "-std=c++26", "-ffreestanding",
        "-fcoro-aligned-allocation",
        "-fno-exceptions", "-fno-rtti", "-mno-red-zone", "-Iinclude",
        "-include", "xc/freestanding.hpp", "-Wall", "-Wextra", "-Werror",
        "-x", "c++-header", "-fsyntax-only",
    ]
    for tree, flags in [
        ("kernel", ["-Ikernel", "-mgeneral-regs-only", "-mcmodel=kernel"]),
        ("user", ["-Iuser"]),
        ("include", []),
    ]:
        paths = sorted((ROOT / tree).rglob("*.hpp"))
        subprocess.run([*common, *flags, *paths], cwd=ROOT, check=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compile", action="store_true",
                        help="also check each guest header alone with freestanding Clang")
    errors = []
    args = parser.parse_args()
    headers = check_headers(errors)
    links = check_links(errors)
    for message in errors:
        print(message, file=sys.stderr)
    if args.compile:
        compile_headers()
    print(f"Checked {headers} headers and {links} local links, {len(errors)} errors")
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
