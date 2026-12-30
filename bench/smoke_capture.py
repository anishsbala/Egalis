"""Exercise the actual collector under Release or ThreadSanitizer."""
from collections import Counter
import os
from pathlib import Path
import sys
import tempfile

import er07
import accounting


def smoke(binary, base):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        client = root / "client.events"
        os.environ["EGALIS_TRACE_CLIENT"] = str(client)
        result = er07.run_trial(binary, base, root, 1, 2, "uniform", 4, 3, 32)
        if result["completed"] != 100 or result["errors"]:
            raise RuntimeError("incomplete trial")
        counts = Counter()
        for node in range(4):
            path = root / f"{node}.events" if node else client
            rows = path.read_text().splitlines()
            if not rows[0].startswith("P "):
                raise RuntimeError("missing process")
            headers = [list(map(int, r.split()[1:])) for r in rows if r.startswith("C ")]
            events = [r.split()[1] for r in rows if r.startswith("E ")]
            if ([r[2] for r in headers] != list(range(1 if node else 5))
                    or any(r[1] != node or r[-1] for r in headers)
                    or sum(r[-2] for r in headers) != len(events)):
                raise RuntimeError("incomplete or misrouted trace")
            windows = [list(map(int, r.split()[1:])) for r in rows if r.startswith("W ")]
            if node and windows:
                raise RuntimeError("unexpected host window")
            if not node:
                if len(windows) != 1 or len(windows[0]) != 5:
                    raise RuntimeError("missing client window")
                start, warm, release, finish, cpu = windows[0]
                if not start <= warm <= release < finish or cpu <= 0:
                    raise RuntimeError("invalid client window")
            offsets = [i for i, r in enumerate(rows) if r.startswith("C ")] + [len(rows)]
            for h, lo, hi in zip(headers, offsets[:-1], offsets[1:], strict=True):
                own = [r for r in rows[lo:hi] if r.startswith("E ")]
                if len(own) != h[-2] or not h[6]:
                    raise RuntimeError("invalid worker capture")
                if not node and sum(r.startswith("E call ") for r in own) != (25 if h[2] else 12):
                    raise RuntimeError("wrong request attribution")
            counts.update(events)
        if counts["call"] != 112 or not all(counts[k] for k in
                ("publish", "decision", "proposal", "sent", "queued", "received", "client_poll")):
            raise RuntimeError("missing paths")
        if bool(counts["observer"]) != binary.endswith("plus"):
            raise RuntimeError("observer isolation")
        summary = accounting.analyze(root, result, binary.endswith("plus"))
        if not summary["joined"]:
            raise RuntimeError("no complete decisive path")
        print("ER10 joined", len(summary["joined"]), summary["unresolved"])
        print("ER10 smoke", binary, dict(counts))


if __name__ == "__main__":
    smoke(sys.argv[1], int(sys.argv[2]))
