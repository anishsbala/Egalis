import unittest
from persistence_cost import estimate


class PublicationBounds(unittest.TestCase):
    def test_contiguous_does_not_mean_coalescible(self):
        host = dict(publish_count=3, adjacent_1ms=2,
                    exclusive=dict(publication=75, poll=25))
        r = estimate([host], 100)
        self.assertEqual(r["safe"], 0)
        self.assertEqual(r["close_pairs"], 2)
        self.assertEqual(r["upper_host_ns"], 75)
        self.assertEqual(r["share"], 0.75)

    def test_no_inter_host_pair_or_overcharge(self):
        host = dict(publish_count=1, adjacent_1ms=1, exclusive=dict(publication=10))
        with self.assertRaises(ValueError):
            estimate([host, host], 10)
        host["adjacent_1ms"] = 0
        host["exclusive"]["publication"] = 11
        with self.assertRaises(ValueError):
            estimate([host], 10)


if __name__ == "__main__":
    unittest.main()
