import csv
from pathlib import Path
import tempfile
import unittest

from scripts.baselines import comparison, observations


class Ledger(unittest.TestCase):
    def test_progress_loss_survives_a_throughput_win(self):
        rate = ("lifegroup", 8, "lifetimes_per_gtsc")
        progress = ("lifegroup", 8, "min_progress")
        trial = {rate: {"a": [650]}, progress: {"a": [190]}}
        before = {rate: {"a": [301]}, progress: {"a": [246]}}
        rows = list(comparison("trial", trial, {}, {}, before))
        self.assertEqual({row[3]: row[-1] for row in rows},
                         {"lifetimes_per_gtsc": 0, "min_progress": 1})

    def test_lane_balance_and_early_progress_are_higher_is_better(self):
        keys = [("holdout_b", 5, metric) for metric in
                ("early_ppm", "fairness_ppm", "worst_lane_p99", "busy")]
        trial = {key: {"a": [100], "b": [10]} for key in keys}
        before = {key: {"a": [50], "b": [20]} for key in keys}
        rows = list(comparison("trial", trial, {}, {}, before))
        self.assertTrue(all(row[-1] == 1 for row in rows))
        before = {key: {"a": [50], "b": [9]} for key in keys}
        rows = list(comparison("trial", trial, {}, {}, before))
        self.assertEqual({row[3]: row[-1] for row in rows},
                         {"early_ppm": 0, "fairness_ppm": 0, "worst_lane_p99": 2, "busy": 2})

    def test_throughput_and_tail_have_opposite_directions(self):
        rate, tail = ("cross", 4, "rpc_per_gtsc"), ("cross", 4, "p99")
        samples = {rate: {"a": [10], "b": [20]}, tail: {"a": [10], "b": [20]}}
        control = {key: {"a": [9], "b": [20]} for key in samples}
        rows = list(comparison("new", samples, {rate: ("last", 12)}, {rate: ("best", 30)},
                               control))
        self.assertEqual(rows[0][-1], 1)
        self.assertEqual(rows[1][5:], [15, 10, 20, "last", 12, 25, "best", 30, -50, 0])
        control[rate]["c"] = [12]
        with self.assertRaisesRegex(ValueError, "unpaired"):
            list(comparison("new", samples, {}, {}, control))

    def test_lane_metrics_are_consistent_within_a_topology(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            def sample(cpus, tag, lanes):
                with (root / f"{cpus}-{tag}.csv").open("w") as stream:
                    writer = csv.writer(stream)
                    writer.writerow(["variant", "workload", "accelerator", "cpus", "boot",
                                     "iteration", *(f"lane{i}_p99" for i in range(lanes))])
                    for i in range(1, 10):
                        writer.writerow(["picked", "targets", "kvm", cpus, tag, i, *range(lanes)])

            sample(2, "a", 1)
            sample(4, "a", 3)
            self.assertEqual(len(observations(root, "picked")), 4)
            sample(4, "b", 1)
            with self.assertRaisesRegex(ValueError, "inconsistent metrics"):
                observations(root, "picked")

    def test_only_complete_boot_series(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "samples.csv"
            with path.open("w") as stream:
                writer = csv.writer(stream)
                writer.writerow(["variant", "workload", "accelerator", "cpus", "boot",
                                 "iteration", "elapsed_tsc", "p99_ns"])
                for i in range(1, 9):
                    writer.writerow(["picked", "deadlines", "kvm", 2, "a", i, i, i * 100])
            with self.assertRaisesRegex(ValueError, "partial"):
                observations(path.parent, "picked")
            for attempt in range(2):
                with path.open("a") as stream:
                    stream.write("picked,deadlines,kvm,2,a,9,9,900\n")
                if attempt == 0:
                    sample = observations(path.parent, "picked")
                    self.assertEqual(len(sample), 2)
                    self.assertEqual(sample["deadlines", 2, "p99_ns"]["a"][-1], 900)
            with self.assertRaisesRegex(ValueError, "duplicate"):
                observations(path.parent, "picked")
