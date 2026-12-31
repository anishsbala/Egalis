import unittest
from collections import Counter
from matrix import schedule, validate, encode, decode


class Matrix(unittest.TestCase):
    def test_balance(self):
        runs = list(schedule())
        self.assertEqual(len(set(runs)), 72)
        validate(runs)
        for offset in range(3):
            self.assertEqual(Counter(x[-1] for x in runs[offset::3]), {"A": 8, "B": 8, "B+": 8})
        for bad in (runs[:-1], runs[:-1]+runs[:1], runs[::-1]):
            with self.assertRaises(ValueError):
                validate(bad)

    def test_export(self):
        row = {"variant": "B", "samples": list(range(5000))}
        parts = encode(0, row, "1.2.rev")
        self.assertGreater(len(parts), 1)
        self.assertEqual(decode(parts), ("1.2.rev", [row]))
        for bad in (parts[:-1], parts+parts, parts[::-1],
                    parts+encode(1, row, "2.2.rev"), encode(1, row, "1.2.rev")):
            with self.assertRaises(ValueError):
                decode(bad)


if __name__ == "__main__":
    unittest.main()
