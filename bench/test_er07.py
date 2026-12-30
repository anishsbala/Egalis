import unittest
from er07 import stream, summarize


class Evidence(unittest.TestCase):
    def test_schedule(self):
        for profile, left in [('uniform', 50), ('hot', 90)]:
            work = stream(profile)
            self.assertEqual(work, stream(profile))
            self.assertEqual(len(work), 112)
            measured = work[12:]
            self.assertEqual(sum(k < 'm' for op, k in measured), left)
            self.assertEqual([sum(op == code for op, k in measured)
                              for code in 'GPC'], [50, 30, 20])
            self.assertEqual(len(set(k for op, k in measured)), 10 if left == 50 else 6)

    def test_failed_attempts(self):
        samples = [[13, 1, 'G', 1, 200, 2, 3], [14, 1, 'P', 0, 900, None, None],
                   [15, 2, 'C', 1, 100, 2, 4]]
        row = summarize(samples, 500000, 2)
        self.assertEqual([row[k] for k in ('offered', 'completed', 'errors', 'ops_s',
                                          'p50_us', 'p95_us', 'p99_us')],
                         [3, 2, 1, 4, 100, 200, 200])
        self.assertEqual(row['by_group'], [1, 1])
        self.assertIsNone(summarize(samples[1:2], 10, 1)['p99_us'])


if __name__ == '__main__':
    unittest.main()
