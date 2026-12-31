"""Repeat the anomalous unprofiled hot single-client control independently."""
import json
from statistics import median

import matrix
from compare_waits import plain, require


def order():
    for rep in range(1,13):
        for v in (("B0","C0") if rep % 2 else ("C0","B0")):
            yield rep, "hot", 1, 1, v


def summarize(rows):
    require([(r["trial"], r["workload"], r["clients"], r["groups"], r["variant"])
             for r in rows] == list(order()), "missing or mixed pairs")
    require(all(r["completed"] == 100 and not r["errors"] for r in rows), "call failures")
    results = {}
    for field in ("ops_s", "p99_us"):
        ratios = []
        for i in range(0,24,2):
            b,c = sorted(rows[i:i+2], key=lambda r:r["variant"])
            ratios.append(c[field]/b[field])
        results[field] = dict(ratios=ratios, median=median(ratios),
                              base_first=median(ratios[::2]), candidate_first=median(ratios[1::2]))
    return results


if __name__ == "__main__":
    binaries = {"B0":"build/er10_raw", "C0":"build/er10_raw_reactor"}
    env = matrix.environment(binaries)
    source = f"{env['run']}.{env['attempt']}.{env['revision']}"
    matrix.emit(0, env, source)
    rows = []
    for i, run in enumerate(order(), 1):
        r = plain(binaries[run[-1]], 22000+i*10, run)
        matrix.emit(i, r, source)
        rows.append(r)
    print("ER10CONTROL", json.dumps(summarize(rows)))
