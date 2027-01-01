"""Compare pinned KVM results by workload, CPU count and metric across stages."""

import argparse
import csv
import hashlib
import statistics
import sys
import tarfile
from collections import defaultdict
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
REPORTS = ROOT / "docs/benchmarks"
LEDGER = REPORTS / "history/stages.csv"
HIGHER_IS_BETTER = ("_per_gtsc", "min_progress", "early_ppm", "fairness_ppm")
METRICS = ("_tsc", "p50", "p95", "p99", "p999", "p50_ms", "p95_ms", "p99_ms",
           "p50_ns", "p95_ns", "p99_ns", "p999_ns", *HIGHER_IS_BETTER)


def records(path):
    with path.open(newline="") as stream:
        yield from csv.DictReader(stream, strict=True)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def samples(directory, variant):
    paths = [directory] if directory.is_file() else sorted(directory.glob("*.csv"))
    for path in paths:
        for row in records(path):
            if "iteration" not in row:
                continue
            # The original capability series embedded the boot tag in the kernel name.
            if directory.name == "capability":
                name, _, tag = row["kernel"].rpartition("-")
                if name != variant or (name == "local" and tag not in ("b", "c")):
                    continue
                row["boot"] = tag
            elif path.name == "parking.csv":
                if row["kernel"] != variant:
                    continue
                row["workload"] = "cross"
            elif row["variant"] != variant:
                continue
            require(row["accelerator"] == "kvm" and row["boot"], f"unknown setup in {path}")
            yield row


def observations(directory, variant):
    """Keep each boot together and reject missing, duplicate or partial samples."""
    groups = defaultdict(dict)
    for row in samples(directory, variant):
        case = (row["workload"], int(row["cpus"]), row["boot"])
        group = groups[case]
        i = int(row["iteration"])
        require(i not in group, f"duplicate {directory} {variant} {case} iteration {i}")
        group[i] = {key: int(value) for key, value in row.items()
                    if key.endswith(METRICS) or key == "busy"}
    require(groups, f"no observations for {directory} {variant}")
    result = defaultdict(dict)
    schemas = {}
    for (work, cpus, tag), group in groups.items():
        require(group.keys() == set(range(1, 10)), f"partial {variant} {work} {cpus} {tag}")
        # The set of measured lanes can grow with the topology. Require
        # every iteration and boot at the same size to report all of them.
        schema = schemas.setdefault((work, cpus), group[1].keys())
        require(schema and all(values.keys() == schema for values in group.values()),
                f"inconsistent metrics for {work}")
        for field in schema:
            result[work, cpus, field][tag] = [sample[field] for sample in group.values()]
    return result


def median(boots):
    return statistics.median(x for values in boots.values() for x in values)


def faster(field, value, reference):
    return value > reference if field.endswith(HIGHER_IS_BETTER) else value < reference


def delta(value, reference):
    if not reference:
        return ["", "", ""]
    name, base = reference
    return [name, base, round((value / base - 1) * 100, 2) if base else ""]


def verify_artifacts(stages):
    """Read active captures directly and scan each cold checkpoint at most once."""
    base = Path("artifacts/benchmarks")
    pending = {}

    def verify(path, stream):
        actual = hashlib.file_digest(stream, "sha256").hexdigest()
        require(actual == pending.pop(path), f"unexpected contents of {path}")

    for stage in stages:
        for name, key in (("xcore.img", "volume_sha256"), ("scaling", "driver_sha256")):
            path = base / stage["capture"] / name
            require(pending.setdefault(path, stage[key]) == stage[key], f"conflicting hashes for {path}")
    for path in list(pending):
        if (ROOT / path).is_file():
            with (ROOT / path).open("rb") as stream:
                verify(path, stream)
    for archive in sorted((ROOT / base / "checkpoints").glob("*/experiments.tar.zst"), reverse=True):
        if not pending:
            break
        # Let ZstdFile bound decompressed reads. The generic pipe reader
        # can copy the entire expanded suffix for every small tar member.
        with tarfile.open(archive, "r:zst", stream=True) as capture:
            for member in capture:
                path = Path(member.name)
                if path in pending and member.isfile():
                    with capture.extractfile(member) as stream:
                        verify(path, stream)
                    if not pending:
                        return
    require(not pending, f"missing capture {next(iter(pending), '')}")


def comparison(stage, data, previous, best, control=None):
    if control is not None:
        require(data.keys() == control.keys(), f"mismatched metrics for {stage}")
    for key, boots in sorted(data.items()):
        work, cpus, field = key
        value = median(boots)
        typical = [statistics.median(run) for run in boots.values()]
        losses = ""
        if control is not None:
            peer = control[key]
            require(boots.keys() == peer.keys(), f"unpaired boots for {stage} {key}")
            losses = sum(faster(field, statistics.median(peer[tag]), statistics.median(run))
                         for tag, run in boots.items())
        yield [stage, work, cpus, field, len(boots), value, min(typical), max(typical),
               *delta(value, previous.get(key)), *delta(value, best.get(key)), losses]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    view = parser.add_mutually_exclusive_group()
    view.add_argument("--history", action="store_true", help="show all stages in time order")
    view.add_argument("--stage", help="compare an existing stage against earlier records")
    view.add_argument("--trial", nargs=2, metavar=("DIRECTORY", "VARIANT"),
                      help="compare new summarize.py exports before registering a decision")
    parser.add_argument("--paired", metavar="CONTROL", help="control variant in the same export")
    parser.add_argument("--workload", nargs="+")
    parser.add_argument("--cpus", nargs="+", type=int)
    parser.add_argument("--metric", nargs="+")
    parser.add_argument("--verify-artifacts", action="store_true",
                        help="also require local archived volumes and drivers")
    args = parser.parse_args()
    if args.paired and not (args.stage or args.trial):
        parser.error("--paired needs --stage or --trial")
    stages = list(records(LEDGER))
    names = [s["stage"] for s in stages]
    require(len(set(names)) == len(names), "duplicate stage")
    if args.stage and args.stage not in names:
        parser.error(f"unknown stage {args.stage}")
    if args.verify_artifacts:
        relevant = stages[:names.index(args.stage) + 1] if args.stage else stages
        verify_artifacts(relevant)
    if args.trial:
        directory, variant = args.trial
        stages.append(dict(stage="trial", source=str(Path(directory).resolve()),
                           variant=variant, role="trial"))
    previous, best, leaders = {}, {}, {}
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow(["stage", "workload", "cpus", "metric", "boots", "median",
                  "min_boot", "max_boot", "previous", "prev_median", "vs_prev_pct",
                  "prior_best", "best_median", "vs_best_pct", "paired_losses"])

    def selected(row):
        return ((not args.workload or row[1] in args.workload)
                and (not args.cpus or row[2] in args.cpus)
                and (not args.metric or row[3] in args.metric))

    for stage in stages:
        name, role = stage["stage"], stage["role"]
        require(role in ("reference", "accepted", "trial"), f"unknown role for {name}")
        directory = REPORTS / stage["source"]
        data = observations(directory, stage["variant"])
        current = name == args.stage or role == "trial"
        control = observations(directory, args.paired) if current and args.paired else None
        for row in comparison(name, data, previous, best, control):
            key, count, value = tuple(row[1:4]), row[4], row[5]
            if (args.history or current) and selected(row):
                out.writerow(row)
            if role == "accepted":
                previous[key] = name, value
            if count >= 2 and (key not in best or faster(key[2], value, best[key][1])):
                best[key] = name, value
                leaders[key] = row
        if current:
            return
    if not args.history:
        out.writerows(row for _, row in sorted(leaders.items()) if selected(row))


if __name__ == "__main__":
    main()
