import unittest
from saturation import classify


class Saturation(unittest.TestCase):
    def test_requires_both_groups_at_each_node(self):
        cases = [dict(node=i, drops={1:1, 2:2}) for i in (1, 2, 3)]
        self.assertTrue(classify(cases))
        self.assertFalse(classify(cases[1:]))
        cases[0]["drops"][1] = 0
        self.assertFalse(classify(cases))

    def test_does_not_infer_from_throughput(self):
        self.assertFalse(classify([dict(node=i, drops={}, ops_s=100) for i in (1, 2, 3)]))


if __name__ == "__main__":
    unittest.main()
