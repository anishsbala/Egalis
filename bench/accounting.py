"""Offline ER10 accounting. Integer monotonic ns on one Linux host per trial."""
from collections import Counter, defaultdict
import math

from quorum import path, Incomplete
from readiness import observe

FIELDS = ("begin end group role requested result error reference bytes leader peer term "
          "probe first index client sequence ack generation fd interest").split()
CHARGE = dict(turn="dispatch", poll="poll", core="core", publish="publication",
              bootstrap="publication", restore="application", apply="application")
STAGES = "encode stage write file_sync close rename directory_sync".split()


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def window(values):
    require(len(values) == 5, "missing phase")
    start, warm, release, finish, cpu = values
    require(0 < start < warm <= release < finish and cpu > 0, "phase order")
    return values


def validate_histogram(meta, bins, durations):
    observed = Counter(n.bit_length() for n in durations)
    require([observed[i] for i in range(33)] == bins and
            len(durations)-sum(bins) == meta["overflow"] and
            max(durations, default=0) == meta["maximum"], "histogram integrity")


def exclusive(rows, lo, hi):
    """Debit a parent only while no deeper charged interval is active."""
    require(hi > lo, "empty interval")
    total = dict.fromkeys((*CHARGE.values(), "residual"), 0)
    stack = []
    cursor = lo

    def charge(end):
        nonlocal cursor
        require(end >= cursor, "backwards time")
        total[CHARGE[stack[-1][0]] if stack else "residual"] += end-cursor
        cursor = end

    spans = sorted((e for e in rows if e["kind"] in CHARGE),
                   key=lambda e: (e["begin"], -e["end"], list(CHARGE).index(e["kind"])))
    turns = [e for e in spans if e["kind"] == "turn"]
    require(turns, "missing turns")
    parents = []
    for e in spans:
        while parents and parents[-1]["end"] <= e["begin"]:
            parents.pop()
        k = e["kind"]
        if parents:
            p = parents[-1]
            require(p["group"] == e["group"] and e["end"] <= p["end"] and
                    ((p["kind"] == "turn" and k in ("core", "poll", "apply", "restore"))
                     or (p["kind"] == "core" and k == "publish")), "invalid full containment")
        else:
            require(k == "turn" or (k == "poll" and e["group"] == 0) or (k in ("bootstrap", "core", "apply", "restore")
                    and e["end"] <= turns[0]["begin"]), "orphan charge")
        parents.append(e)
    for e in spans:
        k, a, b = e["kind"], max(lo, e["begin"]), min(hi, e["end"])
        if b <= a:
            continue
        while stack and stack[-1][1] <= a:
            charge(stack[-1][1])
            stack.pop()
        if stack:
            parent, end = stack[-1]
            valid = ((parent == "turn" and k in ("core", "poll", "apply", "restore"))
                     or (parent == "core" and k == "publish"))
            require(b <= end and valid, f"overlapping charges {parent}/{k}")
        charge(a)
        stack.append((k, b))
    while stack:
        charge(stack[-1][1])
        stack.pop()
    charge(hi)
    require(sum(total.values()) == hi-lo, "elapsed mismatch")
    return total


def publications(rows):
    # Stage records precede their inclusive parent in one thread's emission order.
    parts, retained, written = [], {}, 0
    for r in rows:
        k = r["kind"]
        if k in STAGES:
            parts.append(r)
        if k not in ("publish", "bootstrap"):
            continue
        require(not r["error"] and r["bytes"] > 0 and len(parts) >= 7, "incomplete publication")
        names = [p["kind"] for p in parts]
        require(names == STAGES[:2]+["write"]*(len(parts)-6)+STAGES[3:], "stage order")
        edge = r["begin"]
        for p in parts:
            require(p["group"] == r["group"] and edge <= p["begin"] <= p["end"] <= r["end"],
                    "stage containment")
            require(not p["error"] or (p["kind"] == "write" and p["error"] == 4
                    and not p["bytes"]), "failed stage")
            edge = p["end"]
        volume = sum(p["bytes"] for p in parts if p["kind"] == "write")
        require(volume == r["bytes"] == parts[-2]["bytes"], "write/rename mismatch")
        written += volume
        retained[r["group"]] = volume
        parts.clear()
    require(not parts and retained, "missing publication")
    return written, sum(retained.values())


def distribution(xs):
    xs = sorted(xs)
    if not xs:
        return dict(n=0)
    return dict(n=len(xs), total=sum(xs), maximum=xs[-1],
                **{f"p{p}": xs[math.ceil(len(xs)*p/100)-1] for p in (50, 95, 99)})


def read(file, node, workers):
    rows, captures, phases, pid = [], [], None, None
    current = None
    for line in file.read_text().splitlines():
        tag, *fields = line.split()
        if tag == "P":
            require(pid is None and len(fields) == 1, "process")
            pid = int(fields[0])
        elif tag == "W":
            require(not node and phases is None, "unexpected window")
            phases = window(list(map(int, fields)))
        elif tag == "C":
            version, owner, worker, begin, end, cpu, tick, n, lost = map(int, fields)
            require(version == 1 and owner == node and worker == len(captures)
                    and begin < end and tick > 0 and not lost, "capture header")
            current = dict(begin=begin, end=end, cpu=cpu, tick=tick, n=n, hist={}, counts=Counter(), bins={}, durations=defaultdict(list))
            captures.append(current)
        elif tag == "H":
            name, count, overflow, maximum, *bins = fields
            require(current and name not in current["hist"] and len(bins) == 33
                    and sum(map(int, bins))+int(overflow) == int(count), "histogram")
            current["hist"][name] = dict(n=int(count), overflow=int(overflow), maximum=int(maximum))
            current["bins"][name] = list(map(int, bins))
            if name == "calibration":
                frequencies = list(map(int, bins)) + [int(overflow)]
                highest = max((i for i, n in enumerate(frequencies) if n), default=-1)
                require(min(frequencies) >= 0 and int(maximum) >= 0 and
                        min(int(maximum).bit_length(), 33) == highest, "calibration integrity")
                current["calibration"] = frequencies[:-1]
        elif tag == "E":
            kind, *values = fields
            e = dict(zip(FIELDS, map(int, values), strict=True), node=node, kind=kind, worker=worker)
            require(current["begin"] <= e["begin"] <= e["end"] <= current["end"], "event bounds")
            current["counts"][kind] += 1
            current["durations"][kind].append(e["end"]-e["begin"])
            rows.append(e)
        else:
            raise ValueError("unknown trace record")
    require(pid and len(captures) == workers and (node or phases), "incomplete process")
    for c in captures:
        require(c["hist"]["calibration"]["n"] == 1024, "calibration")
        counts = c.pop("counts")
        bins, durations = c.pop("bins"), c.pop("durations")
        for name in counts:
            validate_histogram(c["hist"][name], bins[name], durations[name])
        require(sum(counts.values()) == c["n"] and counts == {
            k: v["n"] for k, v in c["hist"].items() if k != "calibration"}, "count mismatch")
    return rows, captures, phases, pid

def detail(rows, release, finish):
    data = [r for r in rows if release <= r["begin"] < finish]
    first = min(e["begin"] for e in rows if e["kind"] == "turn")
    return dict(
        startup_ns=first-min(r["begin"] for r in rows),
        leadership=[(r["begin"], r["group"], r["role"], r["reference"])
                    for r in rows if r["kind"] == "role"],
        elections=[(r["begin"], r["group"]) for r in rows
                   if r["kind"] == "timer" and r["role"] != 2],
        heartbeat_lateness=distribution(r["begin"]-r["reference"] for r in data
                                        if r["kind"] == "timer" and r["role"] == 2),
        groups={g: Counter(r["kind"] for r in data if r["group"] == g)
                for g in {e["group"] for e in data}},
        turns=Counter("work" if r["result"] else "empty" for r in data if r["kind"] == "turn"),
        dispatch=Counter(r["result"] for r in data if r["kind"] == "dispatch"),
        bytes=Counter({k: sum(r["bytes"] for r in data if r["kind"] == k)
                       for k in ("send", "read", "write")}),
        publication_residual=sum(r["end"]-r["begin"] for r in rows
                                 if r["kind"] in ("publish", "bootstrap")) -
                             sum(r["end"]-r["begin"] for r in rows if r["kind"] in STAGES))


def analyze(root, trial, plus):
    clients, client_meta, phases, pid = read(root/"client.events", 0, trial["clients"]+1)
    start, warm, release, finish, cpu = phases
    calls = [e for e in clients if e["kind"] == "call"]
    require(sorted(e["reference"] for e in calls) == list(range(1, 113))
            and all(e["result"] == 1 for e in calls), "logical requests")
    for e in calls:
        a, b = (start, warm) if e["reference"] <= 12 else (release, finish)
        require(a <= e["begin"] <= e["end"] <= b, "client phase")
    require((finish-release)//1000 == trial["elapsed_us"], "measured window")
    hosts, events, volume = [], [], 0
    for node in range(1, trial["voters"]+1):
        rows, meta, _, process = read(root/f"{node}.events", node, 1)
        capture = meta[0]
        require(capture["begin"] <= release and capture["end"] >= finish, "host coverage")
        staged, retained = publications(rows)
        volume += retained
        shares = exclusive(rows, release, finish)
        measured = [r for r in rows if release <= r["begin"] < finish]
        polls = [r for r in measured if r["kind"] == "poll"]
        require(polls, "missing server waits")
        report = dict(node=node, pid=process, capture=capture, staged=staged,
                      retained=retained, exclusive=shares, poll_outcomes=Counter(
                          "ready" if r["result"] > 0 else "timeout" if not r["result"]
                          else "eintr" if r["error"] == 4 else "error" for r in polls),
                      zero=sum(r["requested"] == 0 for r in polls),
                      requested_ms=distribution(r["requested"] for r in polls),
                      descriptors=distribution(r["result"] for r in polls if r["result"] > 0),
                      overshoot=distribution(max(0, r["end"]-r["begin"]-1000000*r["requested"])
                                              for r in polls if r["result"] == 0))
        if plus and trial["groups"] == 2:
            report["readiness_measured"] = observe(rows, release, finish)
        report["detail"] = detail(rows, release, finish)
        report["group_turn_gap"] = {
            g: distribution(e["begin"]-e["reference"] for e in measured
                            if e["kind"] == "turn" and e["reference"] and e["group"] == g)
            for g in range(1, trial["groups"]+1)}
        writes = [e for e in measured if e["kind"] == "publish"]
        report["publish_spacing"] = distribution(
            later["begin"]-earlier["end"] for earlier, later in zip(writes, writes[1:]))
        report["adjacent_1ms"] = sum(later["begin"]-earlier["end"] <= 1_000_000
                                     for earlier, later in zip(writes, writes[1:]))
        report["publish_count"] = len(writes)
        report["phase_counts"] = dict(
            startup=Counter(e["kind"] for e in rows if e["begin"] < start),
            warmup=Counter(e["kind"] for e in rows if start <= e["begin"] < warm),
            launch=Counter(e["kind"] for e in rows if warm <= e["begin"] < release),
            teardown=Counter(e["kind"] for e in rows if finish <= e["begin"]))
        hosts.append(report)
        events.extend(rows)
    require(volume == trial["wal_bytes"], "retained volume")
    require(bool(any(e["kind"] == "observer" for e in events)) == (plus and trial["groups"] == 2),
            "unexpected observer")
    decisions = [e for e in events if e["kind"] == "decision" and e["sequence"] > 12]
    samples = {s[0]: s[1] for s in trial["samples"] if s[3]}
    require(len(decisions) == len(samples) == 100 and
            {d["sequence"]: d["group"] for d in decisions} == samples, "decision coverage")
    relevant = [e for e in events if e["kind"] in
                ("proposal", "decision", "queued", "sent", "received", "publish")]
    joined, unresolved = {}, Counter()
    for d in decisions:
        try:
            joined[d["sequence"]] = path(relevant, d)
        except Incomplete as error:
            unresolved[str(error)] += 1
    times, counts = defaultdict(list), Counter()
    for r in events+clients:
        if not release <= r["begin"] < finish:
            continue
        k = r["kind"]
        counts[k] += 1
        times[k].append(r["end"]-r["begin"])
        if k in ("timer", "turn", "service", "accept") and r["reference"]:
            times[k+"_delay"].append(max(0, r["begin"]-r["reference"]))
    cas = Counter(e["requested"] for e in calls if e["reference"] > 12 and e["requested"])
    require(cas[1]+cas[-1] == 20, "missing CAS result")
    return dict(cas_true=cas[1], cas_false=cas[-1], window=phases, client_pid=pid, client_meta=client_meta, hosts=hosts,
                attempts=Counter(e["result"] for e in clients if e["kind"] == "attempt"
                                 and release <= e["begin"] < finish),
                joined=joined, unresolved=unresolved, measured_counts=counts,
                durations={k: distribution(v) for k, v in times.items()})
