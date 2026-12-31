"""Synthetic parser fixtures with no VM or experimental data."""

import csv
from pathlib import Path
import tempfile
import unittest

from scripts import holdout, summarize


STATS = "processes=5 threads=5 free_pages=10000 regions=0 handles=12 in_flight=1\n"
CASE = (
    "HOLDOUT LANE lane=0 client=1 server=1 completed=1471 shared=123 busy=2 early=1471 "
    "ticks=1471000 p99=12000 max_tsc=32000\n"
    "HOLDOUT LANE lane=1 client=2 server=2 completed=1473 shared=107 busy=3 early=0 "
    "ticks=2946000 p99=22000 max_tsc=40000\n"
    "HOLDOUT PASS cpus=3 profile=1 lanes=2 turns=173 completed=2944 shared=230 busy=5 "
    "early_ppm=0 fairness_ppm=500000 elapsed_tsc=3200000 rpc_per_gtsc=920000 p50=10000 "
    "p95=14000 p99=16000 worst_lane_p99=22000 max_tsc=40000\n"
)


def serial(driver):
    return STATS + CASE * (10 if driver == "scaling" else 3) + STATS + "Shutting down xCore\n"


class Holdout(unittest.TestCase):
    def test_lane_ledger(self):
        for driver, first, last in [("scaling", 0, 9), ("locks", 1, 3)]:
            rows = holdout.verify(serial(driver), 3, "holdout_a", driver)
            self.assertEqual(len(rows), 2 * (last - first + 1))
            self.assertEqual(rows[0][:5], [driver, "kvm", 3, first, 0])
            self.assertEqual(rows[-1][:5], [driver, "kvm", 3, last, 1])
            self.assertEqual(len(rows[-1]), len(holdout.COLUMNS))

    def test_fixed_inputs(self):
        expected = {
            "a": [(1471, 123), (1473, 107), (1467, 118), (1462, 105)],
            "b": [(1802, 279), (1794, 691), (1796, 1522), (1788, 277), (1786, 688), (1789, 1516)],
            "c": [(2180, 1911), (2187, 1241), (2190, 1275), (2181, 1882),
                  (2184, 1289), (2178, 1229), (2177, 1912), (2188, 1218)],
        }
        for suffix, totals in expected.items():
            for cpus in (3, 5, 7):
                _, turns, lanes = holdout.plan(cpus, "holdout_" + suffix)
                self.assertEqual([lane[2:4] for lane in lanes], totals[:len(lanes)])
                for client, server, count, shared, prefixes in lanes:
                    self.assertLess(max(client, server), cpus)
                    self.assertTrue(0 < shared < count)
                    ordered = sorted(prefixes)
                    self.assertEqual(len(ordered), turns + 1)
                    widths = {b-a for a, b in zip(ordered, ordered[1:])}
                    self.assertEqual(widths, set(range(1, 17)))

    def test_independent_inputs(self):
        # Frozen workload totals for the 4, 6 and 8 CPU placements.
        cases = {
            "d": (192, 516, (3, 5, 6), (342, 588, 684)),
            "e": (224, 2408, (3, 4, 5), (3624, 4832, 6040)),
            "f": (256, 2048, (4, 6, 8), (5151, 7712, 10287)),
        }
        for suffix, (turns, messages, counts, totals) in cases.items():
            workload = "holdout_" + suffix
            for cpus, count, shared in zip((4, 6, 8), counts, totals, strict=True):
                _, rounds, lanes = holdout.plan(cpus, workload)
                self.assertEqual((rounds, len(lanes)), (turns, count))
                self.assertEqual(sum(lane[3] for lane in lanes), shared)
                for client, server, completed, offered, boundaries in lanes:
                    self.assertEqual(completed, messages)
                    self.assertEqual(len(boundaries), turns + 1)
                    self.assertLess(max(client, server), cpus)
                    self.assertTrue(0 < offered < completed)
            with self.assertRaisesRegex(ValueError, "topology"):
                holdout.plan(5, workload)

    def test_corrupt_warmup_or_profile(self):
        for old, new in [
                ("client=1", "client=0"), ("server=1", "server=2"), ("lane=1", "lane=0"),
                ("completed=1471", "completed=1470"), ("shared=107", "shared=106"),
                ("early=0", "early=1"), ("busy=3", "busy=9000000"),
                ("ticks=1471000", "ticks=1"), ("max_tsc=32000", "max_tsc=42000"),
                ("p99=22000", "p99=22001"), ("p95=14000", "p95=24000"),
                ("early_ppm=0", "early_ppm=1"), ("fairness_ppm=500000", "fairness_ppm=0"),
                ("rpc_per_gtsc=920000", "rpc_per_gtsc=920001"), ("busy=5", "busy=3"),
                ("profile=1", "profile=2"), ("lanes=2", "lanes=2 lanes=2"),
                ("free_pages=10000", "free_pages=9999")]:
            for driver in ("scaling", "locks"):
                original = serial(driver)
                damaged = original.replace(old, new, 1)
                with self.subTest(driver=driver, field=old):
                    self.assertNotEqual(original, damaged)
                    with self.assertRaisesRegex(ValueError, "holdout"):
                        holdout.verify(damaged, 3, "holdout_a", driver)

    def test_missing_or_extra_lanes(self):
        row = CASE.splitlines(True)[0]
        for damaged in (serial("locks").replace(row, "", 1), serial("locks") + row,
                        serial("locks").replace(CASE, "", 1), CASE * 3):
            with self.assertRaises(ValueError):
                holdout.verify(damaged, 3, "holdout_a", "locks")

    def test_csv_cross_check(self):
        with tempfile.TemporaryDirectory() as root:
            folder = Path(root)
            path = folder / "a-holdout_a-scaling-3.csv"
            checks = folder / "checks"
            checks.mkdir()
            (checks / (path.stem + "-kvm.serial.txt")).write_text(serial("scaling"))
            values = holdout.fields(CASE.splitlines()[-1], holdout.SUMMARY)
            with path.open("w") as stream:
                writer = csv.writer(stream)
                writer.writerow(holdout.TIMING)
                for run in range(1, 10):
                    writer.writerow(["kvm", 3, run, *(values[k] for k in holdout.TIMING[3:])])
            detail = []
            summarize.verify(path, detail)
            self.assertEqual(len(detail), 20)
            self.assertEqual(detail[-1][:7],
                             ["holdout_a", folder.name, "a", "scaling", "kvm", 3, 9])
            path.write_text(path.read_text().replace("920000", "920001", 1))
            with self.assertRaisesRegex(ValueError, "disagrees"):
                summarize.verify(path)
