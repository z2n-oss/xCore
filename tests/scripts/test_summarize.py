import struct
import unittest

from scripts.summarize import DRAIN_FIELDS, drain_rows


def report(*rows):
    record = struct.Struct(f"<{len(rows[0])}Q")
    return (struct.pack("<8sII", b"XCDRAIN", record.size, len(rows)) +
            b"".join(record.pack(*row) for row in rows))


class ClosureReport(unittest.TestCase):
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
