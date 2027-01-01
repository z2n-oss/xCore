"""Verify archived KVM boots and export their paired observations with provenance."""

import argparse
import csv
from collections import defaultdict
from pathlib import Path
import re
import statistics
import struct
import subprocess

if __package__:
    from . import holdout
else:
    import holdout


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
            if line.startswith("SHOOT PASS "):
                for key in ("p50", "p95", "p99"):
                    require("protect_" + key in fields, f"missing protection {key}")
                    fields[key] = fields["protect_" + key]
            if "kernel_parallel_peak" in fields:
                fields["kernel_peak"] = fields["kernel_parallel_peak"]
            samples.append(fields | extra)
            extra = {}
    require(len(samples) == 10, "expected warmup and nine samples")
    require(len(resources) >= 2 and resources[-1] == resources[-2], "resource drift")
    return samples[1:]


DRAIN_FIELDS = ["accelerator", "cpus", "cpu", "closures", "contended", "observed",
                "close_tsc", "max_close_tsc", "try_close_busy", "admission_busy", "extensions"]

LOCK_FIELDS = ["accelerator", "cpus", "group", "acquired", "queued", "try_busy", "wait_tsc",
               "held_tsc", "max_wait", "max_hold"]
# Preserve the historical positions of retired groups in mixed exports.
LOCK_GROUPS = ["scheduler", "process", "vm", "region", "pool", "frames", "ready", "handles",
               "route", "word", "timer", "control", "device", "directory"]
PROCESS_GROUPS = [name for name in LOCK_GROUPS if name not in ("scheduler", "ready")]


def drain_rows(prefix, cpus, acquired):
    _, current, payload = prefix.partition(b"XCSCOPE\0")
    if not current:
        _, legacy, payload = prefix.partition(b"XCDRAIN\0")
        if not legacy:
            return []  # K6 predates the separate drain report.
    require(len(payload) >= 8, "truncated closure header")
    width, count = struct.unpack_from("<II", payload)
    require(width in ((56,) if current else (56, 64)) and count == cpus > 0,
            "closure header mismatch")
    require(len(payload) == 8 + cpus * width, "truncated closure report")
    record = struct.Struct("<7Q" if width == 56 else "<8Q")
    rows = []
    tickets = 0
    for cpu, values in enumerate(record.iter_unpack(payload[8:])):
        if current:
            values = (*values[:5], 0, *values[5:])  # No conditional scheduler tickets.
        elif width == 56:
            values = (*values, 0)  # C1 closed the entire domain once per ticket.
        total, busy, active, elapsed, longest, failed, _, extensions = values
        require((not extensions or extensions < total) and
                busy <= total and busy <= active <= busy * (cpus - 1) and
                longest <= elapsed <= longest * total, "inconsistent closure counts")
        tickets += total - extensions + failed
        rows.append(["kvm", cpus, cpu, *values])
    require(tickets == acquired > 0, "scheduler count mismatch")
    return rows


def lock_report(binary, cpus, columns, rows):
    groups = [row[2] for row in rows]
    require(groups and columns == LOCK_FIELDS + ["under_" + name for name in groups],
            "incomplete lock groups")
    current = groups[0] == "process"
    if current:
        require(groups == PROCESS_GROUPS, "invalid process lock groups")
    else:
        # Ready and handles used the same column in different archive versions.
        legacy = [name for name in LOCK_GROUPS if name not in ("process", "ready")]
        ready = [*legacy[:legacy.index("handles")], "ready"]
        require(groups in (legacy[:len(groups)], ready),
                "invalid scheduler lock groups")
    marker = b"XCLOCK2\0" if current else b"XCLOCKS\0"
    prefix, found, payload = binary.partition(marker)
    require(found and cpus > 0, "invalid lock report")
    if current:
        require(b"XCSCOPE\0" not in prefix and b"XCDRAIN\0" not in prefix,
                "unexpected closure report")
        require(len(payload) >= 8 and struct.unpack_from("<II", payload) == (cpus, len(groups)),
                "lock profile dimensions mismatch")
        payload = payload[8:]
    record = struct.Struct(f"<{len(columns) - 3}Q")
    require(len(payload) == len(groups) * record.size, "truncated lock report")
    for row, counts in zip(rows, record.iter_unpack(payload)):
        require(tuple(map(int, row[3:])) == counts, f"incorrect {row[2]} counts")
        if current:
            acquired, queued, _, wait, held, max_wait, max_hold, *under = counts
            require(queued <= acquired and max_wait <= wait and max_hold <= held and
                    (queued or not wait) and (acquired or not held) and max(under) <= acquired,
                    f"inconsistent {row[2]} counts")
    writers = int(rows[0][3])
    if current:
        require(writers, "missing process writer activity")
        return []
    return drain_rows(prefix, cpus, writers)


def lifegroup_runs(serial, cpus, runs):
    # Timing CSVs omit the warmup. Lock profiles contain no guest measurements.
    lines = [line for line in serial.splitlines() if line.startswith("LIFEGROUP PASS ")]
    require(cpus >= 2 and len(lines) == runs, "missing concurrent lifetime run")
    for line in lines:
        row = {key: int(value) for key, value in re.findall(r"\b(\w+)=(\d+)\b", line)}
        require(row["cpus"] == cpus and row["rounds"] == 256 and
                row["completed"] == cpus * 256 and 0 < row["min_progress"] <= 256,
                "incomplete concurrent lifetimes")
        elapsed = row["elapsed_tsc"]
        require(0 < row["p50"] <= row["p95"] <= row["p99"] <= row["max_tsc"] <=
                row["slowest_tsc"] <= elapsed and
                row["lifetimes_per_gtsc"] == row["completed"] * 10**9 // elapsed,
                "invalid concurrent lifetime metrics")


def verify(path, lane_records=None):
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
    if workload.startswith("holdout_"):
        if driver == "scaling":
            require(columns == holdout.TIMING, "incomplete holdout columns")
        detail = holdout.verify(serial, int(cpus), workload, driver)
        if lane_records is not None:
            lane_records.extend([[workload, path.parent.name, round_id, *row] for row in detail])
    if workload == "lifegroup":
        lifegroup_runs(serial, int(cpus), 10 if driver == "scaling" else 3)
    drains = []
    if driver == "scaling":
        require(columns[2:4] == ["iteration", "elapsed_tsc"], "invalid timing header")
        samples = measurements(serial)
        if workload == "streams" and "echo_tsc" in samples[0] and "echo_tsc" not in columns:
            columns.extend(("echo_tsc", "tmpfs_tsc"))
            for sample, row in zip(samples, rows, strict=True):
                row.extend((sample["echo_tsc"], sample["tmpfs_tsc"]))
        for i, (sample, row) in enumerate(zip(samples, rows, strict=True), 1):
            require(row[2] == str(i), "unexpected iteration")
            if workload == "streams" and "echo_tsc" in columns:
                require(all(0 < int(sample[lane]) <= int(sample["elapsed_tsc"])
                            for lane in ("echo_tsc", "tmpfs_tsc")), "invalid stream interval")
            for key, value in zip(columns[3:], row[3:]):
                require(value == sample[key], f"iteration {i} disagrees on {key}")
        if workload == "contend" and "awakened" not in columns:
            # Distinguish a real wake from the peer observing a changed word.
            columns.append("awakened")
            for sample, row in zip(samples, rows):
                require(int(sample["awakened"]) <= int(sample["wakes"]), "invalid wake count")
                row.append(sample["awakened"])
    else:
        require(driver == "locks" and columns[:3] == LOCK_FIELDS[:3], "unknown driver")
        binary = log.with_suffix(".log").read_bytes()
        drains = lock_report(binary, int(cpus), columns, rows)
    return round_id, workload, driver, cpus, columns, rows, drains


def align_lock_groups(header, data, columns, rows):
    """Join by name after native verification. A missing counter stays empty."""
    base = [key for key in header if not key.startswith("under_")]
    combined = ["under_" + group for group in LOCK_GROUPS
                if "under_" + group in header or "under_" + group in columns]
    for keys, records in ((header, data), (columns, rows)):
        present = [key for key in combined if key in keys]
        require(present and keys == base + present, "incompatible lock columns")
        if present != combined:
            # Existing rows already carry workload, variant and boot prefixes.
            index = {key: i for i, key in enumerate(present, -len(present))}
            for row in records:
                row[-len(present):] = [row[index[k]] if k in index else "" for k in combined]
            keys[:] = base + combined


def summarize(variants, destination):
    outputs = {}
    lane_records = []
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
                tag, work, driver, cpus, columns, rows, drains = verify(path, lane_records)
            except (ValueError, KeyError) as error:
                raise ValueError(f"{path} failed verification, {error}") from error
            table = "locks" if driver == "locks" else groups.get(work, work)
            if table == "targets":
                table += "-" + cpus
            header, data = outputs.setdefault(table, (columns, []))
            if driver == "locks" and header != columns:
                # Verification uses the exact native width before joining versions.
                align_lock_groups(header, data, columns, rows)
            require(header == columns, f"{path} changed schema")
            data.extend([[work, variant.name, tag, *row] for row in rows])
            if drains:
                _, profile = outputs.setdefault("drain", (DRAIN_FIELDS, []))
                profile.extend([[work, variant.name, tag, *row] for row in drains])
            if driver == "scaling":
                samples[work, cpus, variant.name].extend(int(row[3]) for row in rows)
    if lane_records:
        outputs["holdout_lanes"] = (holdout.COLUMNS, lane_records)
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
