"""Independent replay checks for the fixed IPC acceptance traces."""

from functools import cache
import re


LANE = "lane client server completed shared busy early ticks p99 max_tsc".split()
SUMMARY = ("cpus profile lanes turns completed shared busy early_ppm fairness_ppm "
           "elapsed_tsc rpc_per_gtsc p50 p95 p99 worst_lane_p99 max_tsc").split()
TIMING = ["accelerator", "cpus", "iteration", "elapsed_tsc",
          *(name for name in SUMMARY if name not in ("cpus", "elapsed_tsc"))]
COLUMNS = ["driver", "accelerator", "cpus", "run", *LANE]
RESOURCES = "processes threads free_pages regions handles in_flight".split()
SCALE = 10**6


def require(ok, why):
    if not ok:
        raise ValueError("holdout " + why)


@cache
def plan(cpus, workload):
    """Reconstruct legal batch boundaries and work from the frozen input."""
    require(cpus in (3, 5, 7), "topology outside acceptance grid")
    names = ("holdout_a", "holdout_b", "holdout_c")
    require(workload in names, "unknown trace")
    profile = names.index(workload) + 1
    lanes, turns = ((max(2, (cpus+1)//2), 173), (cpus-1, 211), (min(8, cpus+1), 257))[profile-1]
    widths = (11, 3, 15, 1, 9, 8, 6, 14, 16, 4, 12, 7, 2, 13, 5, 10)
    agents = []
    for i in range(lanes):
        if profile == 1:
            sender = 1 + i % (cpus - 1)
            receiver = cpus - 1 if i % 2 else sender
        elif profile == 2:
            sender, receiver = cpus - 1 - i, 1 + (i + 1) % (cpus - 1)
        else:
            sender, receiver = (i + 2) % cpus, (2*i + 1) % cpus
        total = shared = 0
        boundaries = {0}
        for turn in range(turns):
            width = widths[(turn + 7*i + 3*profile + 5*(turn//16)) % 16]
            total += width
            boundaries.add(total)
            if profile == 1:
                shared += width if (turn + 5*i) % 13 == 0 else 0
            elif profile == 2:
                shared += sum((5*s + turn + i) % 13 < (2, 5, 11)[i % 3] for s in range(width))
            elif turn % 37 < 19:
                shared += width
            elif turn % 37 < 23:
                shared += (width + 1 - i % 2) // 2
            elif i % 3 == 0:
                shared += sum((s + turn) % 5 != 0 for s in range(width))
        agents.append((sender, receiver, total, shared, frozenset(boundaries)))
    return profile, turns, tuple(agents)


def fields(line, names):
    values = {}
    for pair in line.split()[2:]:
        key, _, value = pair.partition("=")
        require(key not in values and value.isascii() and value.isdecimal(), "malformed field")
        values[key] = int(value)
    require(values.keys() == set(names), "incorrect fields")
    return values


def verify_run(lanes, summary, cpus, workload):
    profile, turns, trace = plan(cpus, workload)
    require((summary["cpus"], summary["profile"], summary["turns"], summary["lanes"]) ==
            (cpus, profile, turns, len(trace)) and len(lanes) == len(trace), "shape mismatch")
    elapsed = summary["elapsed_tsc"]
    rates, progress = [], []
    for i, lane in enumerate(lanes):
        sender, receiver, count, share, boundaries = trace[i]
        require((lane["lane"], lane["client"], lane["server"], lane["completed"], lane["shared"]) ==
                (i, sender, receiver, count, share), "lane work or placement")
        require(lane["early"] in boundaries and lane["busy"] <= count * 4095,
                "invalid progress or retry count")
        require(0 < lane["p99"] <= lane["max_tsc"] <= lane["ticks"] <= elapsed and
                turns <= lane["ticks"], "lane latency")
        rates.append(count * 10**9 // lane["ticks"])
        progress.append(lane["early"] * SCALE // count)
    for name in ("completed", "shared", "busy"):
        require(summary[name] == sum(row[name] for row in lanes), f"incorrect {name} total")
    require(min(rates) > 0 and summary["rpc_per_gtsc"] == summary["completed"] * 10**9 // elapsed and
            summary["fairness_ppm"] == min(rates) * SCALE // max(rates) and
            max(progress) == SCALE and summary["early_ppm"] == min(progress), "rate or fairness")
    tails = [row["p99"] for row in lanes]
    require(0 < summary["p50"] <= summary["p95"] <= summary["p99"] and
            min(tails) <= summary["p99"] <= max(tails) == summary["worst_lane_p99"] and
            summary["max_tsc"] == max(row["max_tsc"] for row in lanes), "aggregate latency")


def verify(serial, cpus, workload, driver):
    """Keep warmup as run zero. Use a distinct column from the timing iteration."""
    require(driver in ("scaling", "locks"), "unknown driver")
    resources, lanes, result = [], [], []
    run = 0 if driver == "scaling" else 1
    for line in serial.splitlines():
        if "processes=" in line:
            snapshot = dict(re.findall(r"\b(\w+)=(\d+)\b", line))
            require(snapshot.keys() >= set(RESOURCES), "incomplete resource snapshot")
            resources.append(tuple(snapshot[key] for key in RESOURCES))
        if line.startswith("HOLDOUT LANE "):
            lanes.append(fields(line, LANE))
        elif line.startswith("HOLDOUT PASS "):
            verify_run(lanes, fields(line, SUMMARY), cpus, workload)
            for row in lanes:
                result.append([driver, "kvm", cpus, run, *(row[k] for k in LANE)])
            lanes.clear()
            run += 1
        elif line.startswith("HOLDOUT "):
            raise ValueError("holdout unexpected outcome")
    require(not lanes and run == (10 if driver == "scaling" else 4), "incomplete series")
    require(len(resources) >= 2 and resources[-1] == resources[-2], "resource drift")
    return result
