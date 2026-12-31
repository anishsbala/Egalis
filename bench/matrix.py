"""One runner per matrix. Use only local synthetic requests and fresh storage."""
import base64
from collections import Counter
import gzip
import hashlib
import json
import os
from pathlib import Path
import platform
import signal
import subprocess
import sys
import tempfile
import time
import uuid

import accounting
from accounting import require
import er07


def schedule():
    for trial in (1, 2, 3):
        for workload in ("uniform", "hot"):
            for clients in (1, 4):
                for groups in ((1, 2) if trial % 2 else (2, 1)):
                    order = ["A", "B", "B+"]
                    if (clients == 4) ^ (workload == "hot"):
                        order.reverse()
                    for i in range(3):
                        yield trial, workload, clients, groups, order[(i+trial-1) % 3]


def validate(runs):
    require(runs == list(schedule()) and len(set(runs)) == 72, "matrix order or coverage")


def encode(i, row, provenance):
    raw = json.dumps(row, separators=(",", ":"), allow_nan=False).encode()
    data = base64.b64encode(gzip.compress(raw, mtime=0)).decode()
    chunks = [data[j:j+4096] for j in range(0, len(data), 4096)]
    return [f"ER10DATA {provenance} {i} {n} {len(chunks)} {part}" for n, part in enumerate(chunks)]


def decode(lines):
    rows, data, seen = [], [], set()
    source = None
    for line in lines:
        _, origin, i, n, total, part = line.split()
        if source is None:
            source = origin
        require(source == origin and int(i) == len(rows), "mixed origin or missing row")
        if not data:
            require(i not in seen, "repeated trial")
            seen.add(i)
            current = i, total
        require(current == (i, total) and len(data) == int(n), "lost or reordered data")
        data.append(part)
        if len(data) == int(total):
            rows.append(json.loads(gzip.decompress(base64.b64decode("".join(data), validate=True))))
            data = []
    require(not data and rows, "truncated export")
    return source, rows


def emit(i, row, provenance):
    for line in encode(i, row, provenance):
        print(line, flush=True)


def command(*args):
    return subprocess.check_output(args, text=True).strip()


def environment(binaries):
    return dict(revision=command("git", "rev-parse", "HEAD"), run=os.getenv("GITHUB_RUN_ID") or uuid.uuid4().hex,
                attempt=os.getenv("GITHUB_RUN_ATTEMPT", "1"), platform=platform.platform(),
                os=platform.freedesktop_os_release()["PRETTY_NAME"], cpu=command("lscpu"),
                filesystem=command("stat", "-f", "-c", "%T", tempfile.gettempdir()),
                quotas={k: Path("/sys/fs/cgroup", k).read_text().strip()
                        for k in ("cpu.max", "memory.max") if Path("/sys/fs/cgroup", k).exists()},
                compiler=command("g++", "--version"), cache="fresh WALs, OS caches uncontrolled",
                flags={key: Path("build/CMakeFiles", Path(v).name+".dir", "flags.make").read_text()
                       for key, v in binaries.items()},
                sha256={key: hashlib.sha256(Path(v).read_bytes()).hexdigest() for key, v in binaries.items()},
                python=platform.python_version(), seed=707)


def idle(binary, base):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        hosts = []
        try:
            for node in range(1, 4):
                hosts.append(subprocess.Popen([binary, str(base), "3", "2", "host", str(node),
                                               str(root/str(node))]))
            time.sleep(1)
            def ticks(h):
                fields = Path(f"/proc/{h.pid}/stat").read_text().rsplit(")", 1)[1].split()
                return int(fields[11])+int(fields[12])
            initial = [ticks(h) for h in hosts]
            begin = time.monotonic_ns()
            time.sleep(2)
            end = time.monotonic_ns()
            final = [ticks(h) for h in hosts]
        finally:
            er07.stop_hosts(hosts)
        require(all(h.returncode == 0 for h in hosts), "idle shutdown")
        results = []
        for node in range(1, 4):
            events, captures, _, pid = accounting.read(root/f"{node}.events", node, 1)
            staged, retained = accounting.publications(events)
            results.append(dict(node=node, pid=pid, capture=captures[0], staged=staged,
                                retained=retained,
                                idle_cpu_ticks=final[node-1]-initial[node-1],
                                ticks_per_sec=os.sysconf("SC_CLK_TCK"),
                                idle_write_bytes=sum(e["bytes"] for e in events if e["kind"] == "write"
                                                     and begin <= e["begin"] < end),
                                exclusive=accounting.exclusive(events, begin, end)))
        return dict(diagnostic="idle", variant="B", hosts=results, window=[begin,end])


def trial(binary, base, run, diagnostic=None):
    rep, workload, clients, groups, variant = run
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        os.environ["EGALIS_TRACE_CLIENT"] = str(root/"client.events")
        row = er07.run_trial(binary, base, root, rep, groups, workload, clients, 3, 32)
        require(row["completed"] == 100 and not row["errors"] and row["fsync_count"] and
                row["wal_bytes"] and all(s[5] is not None for s in row["samples"]), "incomplete ER07")
        require(Counter(s[2] for s in row["samples"]) == {"G":50, "P":30, "C":20}, "operation mix")
        row.update(variant=variant, diagnostic=diagnostic)
        if variant != "A":
            row["analysis"] = accounting.analyze(root, row, variant == "B+")
            require(row["analysis"]["joined"], "no joined path")
        return row


def main():
    def stop(*unused):
        raise SystemExit(143)
    signal.signal(signal.SIGTERM, stop)
    binaries = dict(zip(("A","B","B+"), ("build/er07_benchmark","build/er10_profile","build/er10_plus")))
    env = environment(binaries)
    source = f"{env['run']}.{env['attempt']}.{env['revision']}"
    emit(0, env, source)
    done = []
    for i, run in enumerate(schedule(), 1):
        row = trial(binaries[run[-1]], 21000+10*i, run)
        emit(i, row, source)
        done.append(run)
    validate(done)
    emit(73, idle(binaries["B"], 22000), source)
    for i, (label, workload, workers) in enumerate([
            ("asymmetric", "hot", 4), ("load1", "uniform", 1),
            ("load2", "uniform", 2), ("load4", "uniform", 4)], 74):
        emit(i, trial(binaries["B"], 22000+i*10, (1, workload, workers, 2, "B"), label), source)
    print("ER10 matrix complete", flush=True)


def extract(log):
    lines = Path(log).read_text().splitlines()
    source, rows = decode([line[line.index("ER10DATA "):] for line in lines if "ER10DATA " in line])
    env = rows[0]
    require(source == f"{env['run']}.{env['attempt']}.{env['revision']}", "environment mismatch")
    require(len(rows) == 78 and any(line.endswith("ER10 matrix complete") for line in lines),
            "incomplete run")
    validate([(r["trial"],r["workload"],r["clients"],r["groups"],r["variant"]) for r in rows[1:73]])
    require([r["diagnostic"] for r in rows[73:]] ==
            ["idle","asymmetric","load1","load2","load4"], "diagnostic coverage")
    for row in rows:
        print(json.dumps(row, separators=(",", ":")))


if __name__ == "__main__":
    if len(sys.argv) == 2:
        extract(sys.argv[1])
    else:
        main()
