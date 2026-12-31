"""Single server thread. Bounds assume continuous readiness through service."""
from collections import defaultdict


def observe(rows, lo=0, hi=2**64):
    polls, pairs, services = {}, defaultdict(dict), defaultdict(list)
    for r in sorted(rows, key=lambda r: r["begin"]):
        kind = r["kind"]
        if kind == "poll":
            if r["reference"] in polls:
                raise ValueError("duplicate wait identity")
            polls[r["reference"]] = r
        if kind not in ("before", "after", "ready"):
            continue
        key = tuple(r[k] for k in ("group", "fd", "generation", "interest"))
        if kind == "ready":
            services[key, r["reference"]].append(r)
        else:
            pair = pairs[r["reference"], key]
            if kind in pair:
                raise ValueError("duplicate probe")
            pair[kind] = r

    overlaps, delays, bounds = set(), [], []
    missing = censored = 0
    for (ref, key), pair in pairs.items():
        poll = polls.get(ref)
        if poll and (poll["end"] <= lo or poll["begin"] >= hi):
            continue
        if not poll or len(pair) != 2 or poll["group"] == key[0]:
            missing += 1
            continue
        a, b = pair["before"], pair["after"]
        if not a["begin"] <= a["end"] <= poll["begin"] <= poll["end"] <= b["begin"] <= b["end"]:
            raise ValueError("invalid observer order")
        if a["error"] or b["error"] or poll["error"]:
            missing += 1
            continue
        service = next((s for s in services[key, ref] if s["begin"] >= b["end"]), None)
        if not b["result"] and not a["result"]:
            if service and service["result"]:
                missing += 1  # appeared after both probes
            continue
        if (not service or service["error"] or service["result"] != key[3]
                or b["result"] != key[3] or a["result"] not in (0, key[3])):
            missing += 1
            continue
        if a["result"]:
            overlaps.add(ref)
            censored += 1
            detection = a["end"]
        else:
            bounds.append((a["begin"], b["end"]))
            detection = b["end"]
        delays.append(service["begin"] - detection)
    return dict(observed_overlap=sum(min(hi, polls[k]["end"])-max(lo, polls[k]["begin"]) for k in overlaps),
                after_detection=delays, onset_bounds=bounds, onset_censored=censored,
                unresolved=missing)
