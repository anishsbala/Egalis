"""Matched scheduling intervention with identical workload and no storage changes."""
from collections import Counter
import json
from pathlib import Path
import signal
import sys
import tempfile

import er07
from accounting import require
import matrix


def schedule():
    for trial in (1,2,3):
        for workload in ("uniform", "hot"):
            for workers in (1,4):
                for groups in ((1,2) if trial % 2 else (2,1)):
                    flip = (workload == "hot") ^ (workers == 4) ^ (trial == 2)
                    for suffix in (("", "0") if groups == 1 else ("0", "")):
                        for variant in ("CB" if flip else "BC"):
                            yield trial, workload, workers, groups, variant+suffix


def validate(runs):
    require(runs == list(schedule()) and len(set(runs)) == 96, "scheduler matrix incomplete")


def check_sync(row):
    total = 0
    for h in row["analysis"]["hosts"]:
        hist = h["capture"]["hist"]
        publications = hist["bootstrap"]["n"] + hist.get("publish", {}).get("n", 0)
        require(publications == hist["file_sync"]["n"] == hist["directory_sync"]["n"],
                "sync/publication count")
        require(hist["bootstrap"]["n"] == hist["parent_sync"]["n"], "parent sync")
        total += 2*publications + hist["parent_sync"]["n"]
    require(total == row["fsync_count"], "wrapped sync mismatch")


def plain(binary, base, run):
    trial, workload, clients, groups, variant = run
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        work, proc = er07.execute(binary, base, root, groups, workload, clients, 3, 32)
        require(not list(root.glob("*.events")) and not list(root.glob("*.profile")), "unexpected hooks")
        elapsed, *lines = proc.stdout.splitlines()
        samples = []
        for seq, (line, (op,key)) in enumerate(zip(lines, work[12:], strict=True), 13):
            ok, us = map(int, line.split())
            require(ok == 1 and us >= 0, "plain call failure")
            samples.append([seq, 1 if groups == 1 or key < "m" else 2, op, ok, us])
        require(len(samples) == 100 and Counter(s[2] for s in samples) ==
                {"G":50,"P":30,"C":20}, "plain workload")
        return dict(variant=variant, trial=trial, workload=workload, clients=clients,
                    groups=groups, samples=samples, **er07.summarize(samples, int(elapsed), groups))


def main():
    def stop(*unused):
        raise SystemExit(143)
    signal.signal(signal.SIGTERM, stop)
    binaries = {"B":"build/er10_profile", "C":"build/er10_reactor",
                "B0":"build/er10_raw", "C0":"build/er10_raw_reactor"}
    for variant in ("B0", "C0"):
        symbols = matrix.command("nm", "-C", "--defined-only", binaries[variant])
        require(all(name not in symbols for name in
                    ("er10::", "er07::observe", "__wrap_fsync")), "instrumented raw binary")
    env = matrix.environment(binaries)
    source = f"{env['run']}.{env['attempt']}.{env['revision']}"
    matrix.emit(0, env, source)
    done = []
    for i, run in enumerate(schedule(), 1):
        binary = binaries[run[-1]]
        port = 20000+i*10
        if run[-1].endswith("0"):
            row = plain(binary, port, run)
        else:
            row = matrix.trial(binary, port, run)
            check_sync(row)
        matrix.emit(i, row, source)
        done.append(run)
    validate(done)
    for i, variant in enumerate("BCCBBC", 97):
        row = matrix.idle(binaries[variant], 21000+i*10)
        row["variant"] = variant
        matrix.emit(i, row, source)
    print("ER10B matrix complete", flush=True)


def extract(log):
    lines = Path(log).read_text().splitlines()
    source, rows = matrix.decode([r[r.index("ER10DATA "):] for r in lines if "ER10DATA " in r])
    env = rows[0]
    require(source == f"{env['run']}.{env['attempt']}.{env['revision']}", "environment mismatch")
    require(len(rows) == 103 and any(s.endswith("ER10B matrix complete") for s in lines),
            "missing scheduler export")
    validate([(r["trial"],r["workload"],r["clients"],r["groups"],r["variant"]) for r in rows[1:97]])
    require("".join(r["variant"] for r in rows[97:] if r["diagnostic"] == "idle") == "BCCBBC",
            "idle controls")
    for r in rows:
        print(json.dumps(r, separators=(",", ":")))


if __name__ == "__main__":
    if len(sys.argv) > 1:
        extract(sys.argv[1])
    else:
        main()
