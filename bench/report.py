"""Validate a complete ER07 JSONL export and print matched trial summaries."""
import itertools
import json
import math
from pathlib import Path
import sys

from er07 import stream, WARMUP


def require(test, reason):
    if not test:
        raise ValueError(reason)


def percentile(values, p):
    values = sorted(values)
    return values[math.ceil(len(values) * p / 100) - 1]


def validate(rows):
    require(len(rows) == 24, "expected 24 trials")
    seen = set()
    for row in rows:
        scenario = row["workload"], row["clients"], row["groups"], row["trial"]
        require(scenario not in seen, "duplicate trial")
        seen.add(scenario)
        samples = row["samples"]
        require(row["offered"] == row["completed"] == len(samples) == 100 and
                row["errors"] == 0 and row["warmup"] == WARMUP, "incomplete trial")
        require((row["payload"], row["voters"]) == (32, 3), "unexpected profile")
        counts = [0] * row["groups"]
        work = stream(row["workload"])
        for i, sample in enumerate(samples, WARMUP + 1):
            seq, group, op, ok, client, replication, commit, leader = sample
            expected, key = work[i - 1]
            target = 1 if row["groups"] == 1 or key < "m" else 2
            require((seq, group, op, ok) == (i, target, expected, 1), "workload mismatch")
            require(client > 0 and 0 <= replication <= commit and 1 <= leader <= 3,
                    "invalid timing or leader")
            counts[group - 1] += 1
        require(counts == row["by_group"], "group mismatch")
        require(row["ops_s"] == round(100_000_000 / row["elapsed_us"], 2), "rate mismatch")
        require(min(row[k] for k in ("wal_bytes", "fsync_count", "fsync_us", "core_us")) > 0,
                "missing profile")
        for p in (50, 95, 99):
            require(row[f"p{p}_us"] == percentile([s[4] for s in samples], p),
                    "incorrect client percentile")
    require(seen == set(itertools.product(("hot", "uniform"), (1, 4), (1, 2), (1, 2, 3))),
            "unexpected trial matrix")


def table(rows):
    validate(rows)
    print("| Workload | Clients | Groups | ops/s by trial | Client p50 / p95 / p99 (ms) | Replication / commit p50 (ms) |")
    print("|---|---:|---:|---|---|---|")
    for w, c, g in itertools.product(("uniform", "hot"), (1, 4), (1, 2)):
        trials = sorted((r for r in rows if (r["workload"], r["clients"], r["groups"]) == (w, c, g)),
                        key=lambda r: r["trial"])
        rates = ", ".join(str(t["ops_s"]) for t in trials)
        samples = [s for t in trials for s in t["samples"]]
        def ms(col, p):
            return f"{percentile([s[col] for s in samples], p) / 1000:.3f}"
        print(f"| {w} | {c} | {g} | {rates} | {ms(4,50)} / {ms(4,95)} / {ms(4,99)} | {ms(5,50)} / {ms(6,50)} |")
    print()
    print("| Groups | Sync calls | Sync time (s) | Core time (s) | Final WAL bytes (range) |")
    print("|---:|---:|---:|---:|---:|")
    for g in (1, 2):
        subset = [r for r in rows if r["groups"] == g]
        def total(k):
            return sum(t[k] for t in subset)
        sizes = [r["wal_bytes"] for r in subset]
        print(f"| {g} | {total('fsync_count')} | {total('fsync_us')/1e6:.3f} | "
              f"{total('core_us')/1e6:.3f} | {min(sizes)}–{max(sizes)} |")


if __name__ == "__main__":
    records = [json.loads(line) for line in Path(sys.argv[1]).read_text(encoding="utf8").splitlines()]
    require(len(records) == 25 and "revision" in records[0], "missing revision or extra rows")
    table(records[1:])
