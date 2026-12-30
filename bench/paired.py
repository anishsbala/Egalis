"""Print paired trial summaries for one validated ER10A export."""
import json
from pathlib import Path
from statistics import median
import sys

from accounting import require
from matrix import validate


def span(values):
    return "/".join(f"{x:.3f}" for x in (min(values), median(values), max(values)))


def report(rows):
    require(len(rows) == 78, "missing records")
    env, matrix = rows[0], rows[1:73]
    validate([(r["trial"],r["workload"],r["clients"],r["groups"],r["variant"]) for r in matrix])
    print(env["revision"], env["run"], env["filesystem"], env["compiler"].splitlines()[0])
    indexed = {}
    for r in matrix:
        require(r["errors"] == 0 and r["completed"] == 100 and len(r["samples"]) == 100,
                "incomplete responses")
        indexed[r["workload"],r["clients"],r["variant"],r["groups"],r["trial"]] = r
        if r["variant"] != "A":
            a = r["analysis"]
            require(len(a["joined"])+sum(a["unresolved"].values()) == 100, "coverage")
            for host in a["hosts"]:
                require(sum(host["exclusive"].values()) == a["window"][3]-a["window"][2], "window")
    for workload in ("uniform","hot"):
        for clients in (1,4):
            print(workload, clients)

            def trials(v,g):
                return [indexed[workload, clients, v, g, i] for i in (1,2,3)]

            def ratio(v1,g1,v2,g2,field):
                return span([a[field]/b[field] for a,b in zip(trials(v1,g1),trials(v2,g2))])

            for g in (1,2):
                baseline = trials("A",g)
                print("A", g, "ops",span([x["ops_s"] for x in baseline]),
                      "p99ms",span([x["p99_us"]/1000 for x in baseline]))
                for v1,v2 in (("B","A"),("B+","B")):
                    print(g, v1+"/"+v2, *(ratio(v1,g,v2,g,k) for k in ("ops_s","p99_us")))
            print("A2/A1",ratio("A",2,"A",1,"ops_s"))
            for v in ("B","B+"):
                for g in (1,2):
                    runs = [r["analysis"] for r in trials(v,g)]
                    print(v,g,"joined",sum(len(a["joined"]) for a in runs),
                          "shares",*[span([sum(h["exclusive"][key] for h in a["hosts"])/
                               (3*(a["window"][3]-a["window"][2])) for a in runs])
                               for key in ("poll","publication","core","application","dispatch","residual")])
                    if v == "B+" and g == 2:
                        print("overlap",span([sum(h["readiness_measured"]["observed_overlap"]
                              for h in a["hosts"])/(3*(a["window"][3]-a["window"][2])) for a in runs]))
    for g in (1,2):
        analyses = [r["analysis"] for r in matrix if r["groups"]==g and r["variant"]=="B"]
        paths = [p for a in analyses for p in a["joined"].values()]
        print("B",g,"joined",len(paths),"path_ms",span([sum(p.values())/1e6 for p in paths]))
        print("medians_ms",{k:round(median(p[k] for p in paths)/1e6,4) for k in paths[0]})
        print("oldest joined queue ns",max(max(p["outbound"],p["ack_send"]) for p in paths))
        print("attempts",span([sum(a["attempts"].values()) for a in analyses]))
        print("cas false",sum(a["cas_false"] for a in analyses))
    for d in rows[73:]:
        hosts = d["hosts"] if "hosts" in d else d["analysis"]["hosts"]
        print(d["diagnostic"], d.get("ops_s"),"cpu_ms",sum(h["capture"]["cpu"] for h in hosts)/1e6,
              "staged",sum(h["staged"] for h in hosts),"retained",sum(h["retained"] for h in hosts))
        if "hosts" in d:
            print("idle cpu seconds",sum(h["idle_cpu_ticks"]/h["ticks_per_sec"] for h in hosts),
                  "writes",sum(h["idle_write_bytes"] for h in hosts))


if __name__ == "__main__":
    report([json.loads(line) for line in Path(sys.argv[1]).read_text().splitlines()])
