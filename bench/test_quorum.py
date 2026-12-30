import unittest
from quorum import path, Incomplete


def sample():
    base = dict(group=1, leader=2, peer=3, term=7, probe=9, client=1, sequence=42,
                first=41, index=42, ack=False, error=0)
    return [dict(base, kind=k, begin=b, end=e, node=n, ack=a)
            for k,b,e,n,a in [
                ("proposal", 0, 10, 2, False), ("queued", 11, 11, 2, False),
                ("sent", 12, 13, 2, False), ("received", 16, 30, 3, False),
                ("publish", 18, 27, 3, False), ("queued", 32, 32, 3, True),
                ("sent", 34, 35, 3, True), ("received", 38, 55, 2, True),
                ("publish", 41, 54, 2, False), ("decision", 38, 55, 2, True)]]


class Quorum(unittest.TestCase):
    def test_one_decisive_peer_only(self):
        rows = sample()
        noise = [dict(e, peer=4, node=4 if e["node"] == 3 else 2, probe=3)
                 for e in rows[1:7]]
        p = path(list(reversed(rows + noise)), rows[-1])
        self.assertEqual(p["follower_publish"], 9)
        self.assertEqual(p["commit_publish"], 13)
        self.assertEqual(sum(p.values()), 55)

    def test_missing_ambiguous_or_invalid(self):
        for i in range(9):
            rows = sample()
            with self.assertRaises(Incomplete, msg=str(i)):
                path(rows[:i] + rows[i+1:], rows[-1])
        for i in range(10):
            rows = sample()
            with self.assertRaises(Incomplete, msg=str(i)):
                path(rows + [rows[i]], rows[-1])
        for update in (dict(probe=10), dict(first=43), dict(index=41), dict(group=2)):
            rows = sample()
            rows[1].update(update)
            with self.assertRaises(Incomplete):
                path(rows, rows[-1])

    def test_batched_positions_share_one_probe(self):
        rows = sample()
        for r in rows:
            if r["kind"] == "publish":
                r.update(leader=0, peer=0, term=0, probe=0)
            if r["kind"] not in ("proposal", "decision"):
                r.update(client=0, sequence=0)
            if r["kind"] == "proposal":
                r.update(peer=0, probe=0)
            if r["kind"] in ("publish", "proposal", "decision") or r["ack"]:
                r["first"] = 0
            if r["kind"] == "publish" or (r["ack"] and r["kind"] != "decision"):
                r["index"] = 0
        rows[0]["begin"] = 5
        first = dict(rows[-1], index=41, sequence=41)
        second = rows[-1]
        rows.extend([dict(rows[0], index=41, sequence=41, begin=1, end=4), first])
        self.assertEqual(sum(path(rows, first).values()), 54)
        self.assertEqual(sum(path(rows, second).values()), 50)

    def test_censored_transit(self):
        rows = sample()
        rows[2]["end"] = 17
        with self.assertRaises(Incomplete):
            path(rows, rows[-1])


if __name__ == "__main__":
    unittest.main()
