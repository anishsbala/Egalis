import unittest
from collections import Counter
from compare_waits import schedule, validate, check_sync


class Schedulers(unittest.TestCase):
    def test_single_group_replication(self):
        import repeat_single
        rows = [dict(trial=t, workload=w, clients=c, groups=g, variant=v, errors=0, completed=100,
                     ops_s=(2 if t%2 else 3) if v == "C0" else 1, p99_us=(5 if t%2 else 8) if v == "C0" else 10)
                for t,w,c,g,v in repeat_single.order()]
        report = repeat_single.summarize(rows)
        self.assertEqual(report["ops_s"]["base_first"], 2)
        self.assertEqual(report["ops_s"]["candidate_first"], 3)
        self.assertEqual(report["p99_us"]["base_first"], 0.5)
        self.assertEqual(report["p99_us"]["candidate_first"], 0.8)
        with self.assertRaises(ValueError):
            repeat_single.summarize(rows[:-1])
        rows[0]["errors"] = 1
        with self.assertRaises(ValueError):
            repeat_single.summarize(rows)

    def test_matched_cells(self):
        runs = list(schedule())
        validate(runs)
        self.assertEqual(len(set(runs)), 96)
        self.assertEqual(Counter(r[-1] for r in runs), {"B":24, "C":24, "B0":24, "C0":24})
        self.assertEqual(Counter(r[-1] for r in runs[::2]), {"B":12, "C":12, "B0":12, "C0":12})
        for invalid in (runs[:-1], runs[::-1], runs[:1]+runs[1:-1]+runs[:1]):
            with self.assertRaises(ValueError):
                validate(invalid)

    def test_missing_fsync_cannot_hide_behind_totals(self):
        hist = {k:dict(n=n) for k,n in dict(bootstrap=2, publish=4, file_sync=6,
                                            directory_sync=6, parent_sync=2).items()}
        row = dict(fsync_count=14, analysis=dict(hosts=[dict(capture=dict(hist=hist))]))
        check_sync(row)
        hist["file_sync"]["n"] = 5
        hist["directory_sync"]["n"] = 7
        with self.assertRaises(ValueError):
            check_sync(row)


if __name__ == "__main__":
    unittest.main()
