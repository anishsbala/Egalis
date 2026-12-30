"""Join one applied request on one decisive probe, using common-host ns."""


class Incomplete(ValueError):
    """Censored. Never replace a missing boundary by zero."""


def path(rows, decision):
    d = decision
    leader, peer = d["leader"], d["peer"]
    if not d["ack"] or leader == peer or d["node"] != leader:
        raise Incomplete("decision identity")
    group = [r for r in rows if r["group"] == d["group"]]

    def one(pool, kind, node, **fields):
        matches = [r for r in pool if r["kind"] == kind and r["node"] == node
                   and all(r[k] == v for k, v in fields.items())]
        if len(matches) != 1 or matches[0]["error"]:
            raise Incomplete(f"{kind} missing, failed or ambiguous")
        return matches[0]

    request = {k: d[k] for k in ("client", "sequence", "term", "index", "leader")}
    if one(group, "decision", leader, **request) != d:
        raise Incomplete("decision mismatch")
    p = one(group, "proposal", leader, **request)
    probe = [r for r in group if all(r[k] == d[k] for k in ("leader", "peer", "term", "probe"))]
    q = one(probe, "queued", leader, ack=False)
    send = one(probe, "sent", leader, ack=False)
    follower = one(probe, "received", peer, ack=False)
    for r in (q, send, follower):
        if not (r["first"] <= d["index"] <= r["index"]) or any(
                r[k] != q[k] for k in ("first", "index")):
            raise Incomplete("heartbeat or mismatched range")
    ack = one(probe, "queued", peer, ack=True)
    back = one(probe, "sent", peer, ack=True)
    received = one(probe, "received", leader, ack=True)
    if (received["begin"], received["end"]) != (d["begin"], d["end"]):
        raise Incomplete("response did not drive decision")

    def publication(parent):
        return one([r for r in group if parent["begin"] <= r["begin"] <= r["end"] <= parent["end"]],
                   "publish", parent["node"])

    fp, lp = publication(follower), publication(d)
    # Post-send samples are upper bounds. Reject an overlap rather than
    # attributing a negative transit duration to another stage.
    stages = [p, q, send, follower, ack, back, d]
    if any(r["end"] < r["begin"] for r in stages) or any(
            a["end"] > b["begin"] for a, b in zip(stages, stages[1:])):
        raise Incomplete("overlap or reversed observation")

    def duration(r):
        return r["end"] - r["begin"]

    return dict(proposal=duration(p), enqueue=q["end"]-p["end"],
                outbound=send["end"]-q["end"],
                transit_and_service=follower["begin"]-send["end"],
                follower_publish=duration(fp), follower_other=duration(follower)-duration(fp),
                ack_enqueue=ack["end"]-follower["end"], ack_send=back["end"]-ack["end"],
                return_and_service=d["begin"]-back["end"],
                commit_publish=duration(lp), commit_other=duration(d)-duration(lp))
