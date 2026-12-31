import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from accounting import read
from accounting import exclusive, publications, window, validate_histogram


def event(kind, begin, end, size=0):
    return dict(kind=kind, begin=begin, end=end, group=1, bytes=size, error=0)


class Accounting(unittest.TestCase):
    def test_clip_nested(self):
        rows = [event("turn", 0, 110), event("poll", 0, 20), event("core", 30, 80),
                event("publish", 40, 70), event("file_sync", 45, 65),
                event("apply", 80, 90)]
        t = exclusive(rows, 10, 120)
        self.assertEqual(t, dict(poll=10, dispatch=30, core=20, publication=30,
                                 application=10, residual=10))
        for bad in (event("poll", 15, 25), event("apply", 35, 55), event("core", 32, 55)):
            with self.assertRaises(ValueError):
                exclusive(rows+[bad], 10, 120)

    def test_joint_wait_charged_once(self):
        poll = event("poll", 1, 10) | {"group": 0}
        a = event("turn", 10, 12)
        b = event("turn", 12, 14) | {"group": 2}
        result = exclusive([poll, a, b], 1, 14)
        self.assertEqual(result["poll"], 9)
        self.assertEqual(result["dispatch"], 4)
        with self.assertRaises(ValueError):
            exclusive([poll, poll, a, b], 1, 14)

    def test_orphans(self):
        for rows in ([], [event("poll", 1, 4)],
                     [event("turn", 0, 5), event("publish", 1, 4)],
                     [event("turn", 0, 5), event("core", 1, 3), event("publish", 2, 4)]):
            with self.assertRaises(ValueError):
                exclusive(rows, 2, 3)

    def test_histogram_integrity(self):
        h = dict(n=2, maximum=5, overflow=0)
        bins = [0]*33
        bins[2] = bins[3] = 1
        validate_histogram(h, bins, [2, 5])
        for durations in ([0, 5], [2, 6], [2, 2**34]):
            with self.assertRaises(ValueError):
                validate_histogram(h, bins, durations)

    def test_calibration_header(self):
        with TemporaryDirectory() as tmp:
            file = Path(tmp)/"host.events"
            for bins, maximum in (([-1, 1025], 1), ([0, 1024], 4)):
                values = " ".join(map(str, bins + [0]*31))
                file.write_text(f"P 1\nC 1 1 0 1 10 3 1 0 0\nH calibration 1024 0 {maximum} {values}\n")
                with self.assertRaises(ValueError):
                    read(file, 1, 1)

    def test_missing_phase(self):
        for values in ([], [1, 2, 3], [5, 2, 3, 4, 5], [1, 2, 3, 3, 1]):
            with self.assertRaises(ValueError):
                window(values)

    def test_bytes_and_sync(self):
        stages = ["encode", "stage", "write", "file_sync", "close", "rename", "directory_sync"]
        rows = [event(kind, i, i+1, 8 if kind in ("write", "rename") else 0)
                for i, kind in enumerate(stages)]
        rows.append(event("bootstrap", 0, 8, 8))
        self.assertEqual(publications(rows), (8, 8))
        for i in range(8):
            with self.assertRaises(ValueError):
                publications(rows[:i] + rows[i+1:])
        rows[2]["bytes"] = 7
        with self.assertRaises(ValueError):
            publications(rows)


if __name__ == "__main__":
    unittest.main()
