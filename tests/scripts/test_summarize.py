import struct
import unittest

from scripts.summarize import DRAIN_FIELDS, align_lock_groups, drain_rows, lifegroup_runs, measurements


def report(*rows, signature=b"XCDRAIN"):
    record = struct.Struct(f"<{len(rows[0])}Q")
    return (struct.pack("<8sII", signature, record.size, len(rows)) +
            b"".join(record.pack(*row) for row in rows))


class Shootdown(unittest.TestCase):
    def test_protection_distribution(self):
        stats = "processes=5 threads=5 free_pages=99 regions=1 handles=12 in_flight=0\n"
        row = ("SHOOT PASS cpus=2 elapsed_tsc=900 protect_p50=20 protect_p95=30 "
               "protect_p99=50\n")
        trace = stats + row * 10 + stats
        self.assertEqual(measurements(trace)[-1]["p99"], "50")
        with self.assertRaisesRegex(ValueError, "missing protection p99"):
            measurements(trace.replace("protect_p99", "gap_p99"))


class LockColumns(unittest.TestCase):
    def test_new_group_in_either_order(self):
        for reverse in (False, True):
            before = ["group", "under_scheduler"]
            after = [*before, "under_timer"]
            old = [["scheduler", "2"]]
            new = [["scheduler", "3", "0"], ["timer", "1", "4"]]
            if reverse:
                align_lock_groups(after, new, before, old)
            else:
                align_lock_groups(before, old, after, new)
            self.assertEqual(before, after)
            self.assertEqual(old, [["scheduler", "2", ""]])
            self.assertEqual(new, [["scheduler", "3", "0"], ["timer", "1", "4"]])

    def test_unrelated_changes(self):
        for new in (["group", "under_vm", "under_scheduler"], ["group", "under_scheduler", "us"]):
            with self.assertRaises(ValueError):
                align_lock_groups(["group", "under_scheduler"], [], new, [])


class ClosureReport(unittest.TestCase):
    def test_blocking_writer(self):
        row = (5, 1, 1, 55, 20, 19, 3)
        blob = report(row, (0,) * 7, signature=b"XCSCOPE")
        self.assertEqual(drain_rows(blob, 2, 2)[0],
                         ["kvm", 2, 0, 5, 1, 1, 55, 20, 0, 19, 3])
        with self.assertRaisesRegex(ValueError, "scheduler count"):
            drain_rows(blob, 2, 5)
        with self.assertRaisesRegex(ValueError, "header mismatch"):
            drain_rows(report((*row, 0), signature=b"XCSCOPE"), 1, 2)

    def test_archived_layouts(self):
        self.assertEqual(drain_rows(b"before closure accounting", 2, 1), [])
        old = (2, 1, 1, 80, 60, 1, 2)
        rows = drain_rows(b"log" + report(old, (0,) * 7), 2, 3)
        self.assertEqual(rows, [["kvm", 2, 0, *old, 0], ["kvm", 2, 1, *([0] * 8)]])
        self.assertEqual(len(rows[0]), len(DRAIN_FIELDS))

    def test_repeated_encounters_in_one_ticket(self):
        # The same peer may be observed once in each of two extensions.
        row = (3, 2, 2, 30, 10, 1, 2, 2)
        blob = report(row, (0,) * 8)
        self.assertEqual(drain_rows(blob, 2, 2)[0], ["kvm", 2, 0, *row])
        with self.assertRaisesRegex(ValueError, "scheduler count"):
            drain_rows(blob, 2, 4)

    def test_bad_header_or_payload(self):
        blob = report((1, 0, 0, 5, 5, 0, 0, 0))
        for bad in [blob[:8], blob[:15], blob[:-1], blob + b"x", report((0,) * 9),
                    struct.pack("<8sII", b"XCDRAIN", 56, 0)]:
            with self.subTest(size=len(bad)), self.assertRaises(ValueError):
                drain_rows(bad, 1, 1)
        with self.assertRaises(ValueError):
            drain_rows(blob, 2, 1)

    def test_impossible_counters(self):
        for row in [
                (2, 3, 3, 6, 3, 0, 0, 1),  # more busy closures than closures
                (2, 2, 1, 6, 3, 0, 0, 1),  # missed an observed peer
                (2, 1, 2, 6, 3, 0, 0, 1),  # more observations than remote CPUs
                (2, 0, 0, 6, 7, 0, 0, 1),  # maximum exceeds total
                (2, 0, 0, 6, 2, 0, 0, 1),  # sum exceeds possible durations
                (2, 0, 0, 6, 3, 1, 0, 2),  # extensions without initial closure
                (2, 0, 0, 6, 3, 2, 0, 3),  # extension counter underflow
        ]:
            with self.subTest(row=row), self.assertRaisesRegex(ValueError, "closure counts"):
                drain_rows(report(row, (0,) * 8), 2, 1)
        with self.assertRaises(ValueError):
            drain_rows(report((0,) * 8), 1, 0)


class ConcurrentLifetimes(unittest.TestCase):
    sample = ("LIFEGROUP PASS cpus=2 rounds=256 completed=512 min_progress=231 "
              "elapsed_tsc=1000000 slowest_tsc=999999 lifetimes_per_gtsc=512000 "
              "p50=3100 p95=4100 p99=6900 max_tsc=9100\n")

    def test_timing_and_profile(self):
        for runs in (10, 3):
            lifegroup_runs(self.sample * runs, 2, runs)
            with self.assertRaises(ValueError):
                lifegroup_runs(self.sample * (runs - 1), 2, runs)

    def test_large_concurrent_groups(self):
        for cpus in (9, 64, 65, 255):
            count = cpus * 256
            row = (self.sample.replace("cpus=2", f"cpus={cpus}")
                   .replace("completed=512", f"completed={count}")
                   .replace("gtsc=512000", f"gtsc={count * 1000}"))
            lifegroup_runs(row, cpus, 1)
            with self.assertRaises(ValueError):
                lifegroup_runs(row, cpus - 1, 1)

    def test_bad_warmup(self):
        for old, new in [("completed=512", "completed=511"), ("min_progress=231", "min_progress=0"),
                         ("p95=4100", "p95=7400"), ("gtsc=512000", "gtsc=512001")]:
            with self.subTest(field=old), self.assertRaises(ValueError):
                lifegroup_runs(self.sample.replace(old, new) + self.sample * 9, 2, 10)
