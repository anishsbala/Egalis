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

    def test_reject_ambiguous_or_inverted_leader_measurements(self):
        # Minimized controls for the error in 52811161038 attempt 1.
        # The raw failed trial did not retain its own four-column records.
        from pathlib import Path
        from tempfile import TemporaryDirectory
        from unittest.mock import patch
        import er07
        with TemporaryDirectory() as tmp, patch.object(er07, "execute", return_value=([], None)):
            root = Path(tmp)
            (root/"2.profile").write_text("2 1 1\n13 2 5 10\n")
            for line in ("13 3 4 8", "14 3 -1 5", "14 3 8 7"):
                with self.subTest(line=line):
                    (root/"3.profile").write_text("2 1 1\n"+line+"\n")
                    with self.assertRaisesRegex(RuntimeError, "ambiguous or invalid"):
                        er07.run_trial("", 0, root, 1, 2, "uniform", 4, 3, 32)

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
