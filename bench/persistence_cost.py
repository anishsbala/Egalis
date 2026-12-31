"""Decision-only bounds for synchronous publication. No latency prediction."""
import json
from pathlib import Path
import sys

from accounting import require
from compare_waits import validate, check_sync
from wait_report import bounds


def estimate(hosts, elapsed):
    require(elapsed > 0 and hosts, "window")
    for h in hosts:
        require(0 <= h["adjacent_1ms"] <= max(0, h["publish_count"]-1), "impossible pairs")
        require(all(t >= 0 for t in h["exclusive"].values())
                and sum(h["exclusive"].values()) == elapsed, "overlapping charges")
    charged = sum(h["exclusive"]["publication"] for h in hosts)
    return dict(starts=sum(h["publish_count"] for h in hosts),
                close_pairs=sum(h["adjacent_1ms"] for h in hosts),
                safe=0, upper_host_ns=charged, share=charged/(len(hosts)*elapsed))


def report(rows):
    require(len(rows) == 103, "incomplete comparison export")
    validate([(r["trial"],r["workload"],r["clients"],r["groups"],r["variant"]) for r in rows[1:97]])
    for variant in ("B", "C"):
        results = []
        for r in rows[1:97]:
            if r["variant"] != variant or r["groups"] != 2:
                continue
            check_sync(r)
            a = r["analysis"]
            results.append(estimate(a["hosts"], a["window"][3]-a["window"][2]))
        print(variant, {k:sum(v[k] for v in results) for k in ("starts","close_pairs","safe","upper_host_ns")})
        print("share", bounds(v["share"] for v in results),
              "aggregate host ms per 100 calls", bounds(v["upper_host_ns"]/1e6 for v in results))


if __name__ == "__main__":
    report([json.loads(r) for r in Path(sys.argv[1]).read_text().splitlines()])
