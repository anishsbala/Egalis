"""Local admission saturation. Distinct from a throughput plateau or disk saturation."""
from collections import Counter
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

import accounting
import er07
import matrix


def classify(hosts):
    return (len(hosts) == 3 and {h["node"] for h in hosts} == {1, 2, 3}
            and all(h["drops"].get(g, 0) > 0 for h in hosts for g in (1, 2)))


def ticks(proc):
    fields = Path(f"/proc/{proc.pid}/stat").read_text().rsplit(")", 1)[1].split()
    return int(fields[11])+int(fields[12])


def exercise(binary, base, root):
    hosts, channels = [], []
    try:
        for node in range(1, 4):
            hosts.append(subprocess.Popen([binary, str(base), "3", "2", "host", str(node),
                                           str(root/str(node))]))
        time.sleep(1)
        accounting.require(all(h.poll() is None for h in hosts), "host unavailable")
        initial = list(map(ticks, hosts))
        start = time.monotonic_ns()
        # Round-robin across six listeners. No payload, no retries. Hold for
        # less than the existing connection expiry, then close every socket.
        for _ in range(40):
            for port in range(base, base+6):
                channels.append(socket.create_connection(("127.0.0.1", port), timeout=0.2))
            time.sleep(0.005)
        time.sleep(0.5)
        end = time.monotonic_ns()
        final = list(map(ticks, hosts))
        accounting.require(end-start < 2_000_000_000, "diagnostic exceeded expiry")
    finally:
        for s in channels:
            s.close()
        er07.stop_hosts(hosts)
    accounting.require(all(h.returncode == 0 for h in hosts), "host failure")
    results = []
    for node in range(1, 4):
        rows, meta, _, pid = accounting.read(root/f"{node}.events", node, 1)
        accounting.require(pid == hosts[node-1].pid and meta[0]["begin"] <= start < end <= meta[0]["end"],
                           "capture window")
        measured = [e for e in rows if start <= e["begin"] < end]
        staged, retained = accounting.publications(rows)
        results.append(dict(node=node, cpu_ticks=final[node-1]-initial[node-1],
                            drops=Counter(e["group"] for e in measured if e["kind"] == "admission_drop"),
                            accepted=Counter(e["group"] for e in measured
                                             if e["kind"] == "accept" and not e["error"]),
                            write_bytes=sum(e["bytes"] for e in measured if e["kind"] == "write"),
                            file_sync=sum(e["kind"] == "file_sync" for e in measured),
                            directory_sync=sum(e["kind"] == "directory_sync" for e in measured),
                            staged_full=staged, retained=retained,
                            exclusive=accounting.exclusive(rows, start, end)))
    print("ER10SAT", json.dumps(dict(run=os.getenv("GITHUB_RUN_ID"), revision=matrix.command(
          "git", "rev-parse", "HEAD"), ticks_per_sec=os.sysconf("SC_CLK_TCK"), start=start,
          end=end, hosts=results, saturated=classify(results))), flush=True)
    accounting.require(classify(results), "inconclusive admission pressure")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        exercise(sys.argv[1], int(sys.argv[2]), Path(tmp))
