"""Replay xmake C++ commands under Clang instrumentation, one unit at a time."""

import argparse
from contextlib import nullcontext
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def sections(binary):
    data = subprocess.check_output(["llvm-size", "-A", binary], text=True)
    text = rodata = 0
    for line in data.splitlines():
        fields = line.split()
        if len(fields) < 2:
            continue
        if fields[0].startswith(".text"):
            text += int(fields[1])
        elif fields[0].startswith((".rodata", ".rdata")):
            rodata += int(fields[1])
    return text, rodata


def measure(row, symbols):
    # Each trace can dwarf the object. Reduce it before starting the next.
    with tempfile.TemporaryDirectory() as tmp:
        obj = Path(tmp, "unit.o")
        args = row["arguments"].copy()
        args[args.index("-o") + 1] = str(obj)
        subprocess.run([*args, "-ftime-trace", "-ftime-trace-granularity=0", "-fstack-usage"],
                       check=True, cwd=row["directory"])
        trace = json.loads(obj.with_suffix(".json").read_bytes())["traceEvents"]
        counts = {}
        for kind in ("InstantiateClass", "InstantiateFunction"):
            details = {e["args"]["detail"] for e in trace
                       if e["name"] == kind and "detail" in e.get("args", {})}
            counts[kind] = len(details)
            if symbols:
                for name in sorted(details):
                    symbols.writerow((row["file"], kind, name))
        timings = {e["name"]: e["dur"] for e in trace
                   if e["name"] in ("Total Frontend", "Total ExecuteCompiler")}
        stack = obj.with_suffix(".su")
        # An inactive diagnostic unit can have no definitions or .su file.
        frames = stack.read_text().splitlines() if stack.exists() else []
        largest = max((int(line.split("\t")[-2]) for line in frames), default=0)
        functions = subprocess.check_output(
            ["llvm-nm", "--defined-only", "--format=posix", obj], text=True)
        emitted = sum(line.split()[1] in {"T", "t", "W"} for line in functions.splitlines()
                      if len(line.split()) >= 2)
        return (*counts.values(), emitted, *sections(obj), largest,
                timings["Total Frontend"], timings["Total ExecuteCompiler"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("targets", nargs="+", help="target names in the xmake database")
    parser.add_argument("--database", type=Path, default=Path("build/compile_commands.json"))
    parser.add_argument("--details", type=Path, help="optional specialization inventory CSV")
    args = parser.parse_args()
    rows = []
    for row in json.loads(args.database.read_bytes()):
        if not row["file"].endswith(".cpp"):
            continue
        flags = row["arguments"]
        parts = Path(flags[flags.index("-o") + 1]).parts
        target = parts[parts.index(".objs") + 1]
        if target in args.targets:
            rows.append((target, row))
    missing = set(args.targets) - {name for name, _ in rows}
    if missing:
        parser.error(f"no C++ commands for {sorted(missing)}")
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow(("target", "file", "classes", "functions", "emitted", "text", "rodata",
                  "max_frame", "frontend_us", "compile_us"))
    with (args.details.open("w", newline="") if args.details else nullcontext()) as file:
        symbols = csv.writer(file) if args.details else None
        if symbols:
            symbols.writerow(("file", "event", "name"))
        for name, row in sorted(rows, key=lambda item: (item[0], item[1]["file"])):
            out.writerow((name, row["file"], *measure(row, symbols)))


if __name__ == "__main__":
    main()
