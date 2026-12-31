"""Verify archived KVM boots and export their paired observations with provenance."""

import argparse
import csv
from collections import defaultdict
from pathlib import Path
import re
import statistics
import struct
import subprocess


def require(condition, description):
    if not condition:
        raise ValueError(description)


def measurements(serial):
    samples = []
    resources = []
    extra = {}
    for line in serial.splitlines():
        fields = dict(re.findall(r"\b(\w+)=(\d+)\b", line))
        if "processes" in fields:
            resources.append([fields[k] for k in
                              ("processes", "threads", "free_pages", "regions",
                               "handles", "in_flight")])
        prefix = re.match(r"(?:contend op=)?((?:targets|protect|snapshot)\d+|ipc|yield16|wake) ", line)
        if prefix:
            extra.update({f"{prefix[1]}_{k}": v for k, v in fields.items()})
        if " PASS " in line and "elapsed_tsc" in fields:
            if "kernel_parallel_peak" in fields:
                fields["kernel_peak"] = fields["kernel_parallel_peak"]
            samples.append(fields | extra)
            extra = {}
    require(len(samples) == 10, "expected warmup and nine samples")
    require(len(resources) >= 2 and resources[-1] == resources[-2], "resource drift")
    return samples[1:]


def verify(path):
    round_id, workload, driver, cpus = path.stem.split("-")
    with path.open(newline="") as stream:
        columns, *rows = csv.reader(stream)
    require(columns[:2] == ["accelerator", "cpus"], "invalid columns")
    require(len(set(columns)) == len(columns), "duplicate columns")
    require(all(len(row) == len(columns) and row[:2] == ["kvm", cpus] for row in rows),
            "inconsistent row or machine")
    log = path.parent / "checks" / (path.stem + "-kvm")
    serial = Path(str(log) + ".serial.txt").read_text(errors="replace")
    require("Shutting down xCore" in serial, "missing shutdown")
    if driver == "scaling":
        require(columns[2:4] == ["iteration", "elapsed_tsc"], "invalid timing header")
        samples = measurements(serial)
        for i, (sample, row) in enumerate(zip(samples, rows, strict=True), 1):
            require(row[2] == str(i), "unexpected iteration")
            for key, value in zip(columns[3:], row[3:]):
                require(value == sample[key], f"iteration {i} disagrees on {key}")
        if workload == "contend" and "awakened" not in columns:
            # Distinguish a real wake from the peer observing a changed word.
            columns.append("awakened")
            for sample, row in zip(samples, rows):
                require(int(sample["awakened"]) <= int(sample["wakes"]), "invalid wake count")
                row.append(sample["awakened"])
    else:
        require(driver == "locks" and columns[2] == "group", "unknown driver")
        groups = [key.removeprefix("under_") for key in columns if key.startswith("under_")]
        require([row[2] for row in rows] == groups and groups, "incomplete lock groups")
        binary = log.with_suffix(".log").read_bytes()
        marker = b"XCLOCKS\0"
        record = struct.Struct(f"<{len(columns) - 3}Q")
        payload = binary.partition(marker)[2]
        require(len(payload) == len(groups) * record.size, "truncated lock report")
        for row, counts in zip(rows, record.iter_unpack(payload)):
            require(tuple(map(int, row[3:])) == counts, f"incorrect {row[2]} counts")
    return round_id, workload, driver, cpus, columns, rows


def summarize(variants, destination):
    outputs = {}
    samples = defaultdict(list)
    groups = {"cross": "channels", "grants": "channels", "siblings": "handles",
              "fanin_grants": "fanin"}
    require(len({p.name for p in variants}) == len(variants), "duplicate variant")
    reference = None
    for variant in variants:
        subprocess.run(["sha256sum", "--check", "--quiet", "SHA256SUMS"],
                       check=True, cwd=variant)
        paths = sorted(variant.glob("*.csv"))
        names = {p.name for p in paths}
        if reference is None:
            reference = names
        require(names == reference and names, f"unpaired boots in {variant}")
        for path in paths:
            try:
                tag, work, driver, cpus, columns, rows = verify(path)
            except (ValueError, KeyError) as error:
                raise ValueError(f"{path} failed verification, {error}") from error
            table = "locks" if driver == "locks" else groups.get(work, work)
            if table == "targets":
                table += "-" + cpus
            header, data = outputs.setdefault(table, (columns, []))
            require(header == columns, f"{path} changed schema")
            data.extend([[work, variant.name, tag, *row] for row in rows])
            if driver == "scaling":
                samples[work, cpus, variant.name].extend(int(row[3]) for row in rows)
    if destination:
        destination.mkdir(parents=True, exist_ok=False)
        for table, (columns, rows) in outputs.items():
            with (destination / f"{table}.csv").open("x", newline="") as stream:
                writer = csv.writer(stream, lineterminator="\n")
                writer.writerow(["workload", "variant", "boot", *columns])
                writer.writerows(rows)
    print("Median elapsed TSC by workload and CPU count")
    print("workload,cpus," + ",".join(v.name for v in variants))
    for work, cpus in sorted({(w, c) for w, c, _ in samples}):
        medians = [statistics.median(samples[work, cpus, v.name]) for v in variants]
        print(work, cpus, *medians, sep=",")
    print(f"Verified {len(reference) * len(variants)} boots")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("variants", type=Path, nargs="+", help="one directory per variant")
    parser.add_argument("--export", type=Path, help="write normalized CSVs to a new directory")
    args = parser.parse_args()
    summarize(args.variants, args.export)
