import unittest
from readiness import observe


def record(kind, begin, end, fd=7, generation=1, interest=1, result=1, ref=9):
    return dict(kind=kind, begin=begin, end=end, fd=fd, generation=generation,
                group=1, interest=interest, result=result, reference=ref, error=0)


class Readiness(unittest.TestCase):
    def setUp(self):
        self.rows = [record("before", 1, 2), record("poll", 3, 13) | {"group": 2},
                     record("after", 14, 15), record("ready", 17, 18)]

    def test_once_for_two_descriptors(self):
        rows = self.rows + [r | {"fd": 8} for r in self.rows if r["kind"] != "poll"]
        report = observe(rows)
        self.assertEqual(report["observed_overlap"], 10)
        self.assertEqual(report["after_detection"], [15, 15])
        self.assertEqual(report["onset_censored"], 2)

    def test_clip_overlap_only(self):
        r = observe(self.rows, 5, 8)
        self.assertEqual(r["observed_overlap"], 3)
        self.assertEqual(r["after_detection"], [15])

    def test_missing_or_stale(self):
        for patch in (dict(generation=2), dict(interest=4), dict(result=0), dict(error=1)):
            rows = [*self.rows[:-1], self.rows[-1] | patch]
            self.assertEqual(observe(rows)["observed_overlap"], 0)
        self.assertEqual(observe(self.rows[:-1])["observed_overlap"], 0)

    def test_late_readiness_unresolved(self):
        self.rows[0]["result"] = self.rows[2]["result"] = 0
        self.assertEqual(observe(self.rows)["unresolved"], 1)

    def test_bound_not_overlap(self):
        self.rows[0]["result"] = 0
        r = observe(self.rows)
        self.assertEqual(r["observed_overlap"], 0)
        self.assertEqual(r["onset_bounds"], [(1, 15)])
        self.assertEqual(r["after_detection"], [2])


if __name__ == "__main__":
    unittest.main()
