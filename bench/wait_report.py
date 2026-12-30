"""Analyze one complete compare_waits export. Times are in milliseconds."""
import json
from pathlib import Path
from statistics import median
import sys

from accounting import require
from compare_waits import validate, check_sync


def bounds(values):
    data = list(values)
    return "/".join(f"{n:.3f}" for n in (min(data), median(data), max(data)))


def main(rows):
    require(len(rows) == 103, "incomplete")
    env, runs = rows[0], rows[1:97]
    print(env["revision"], env["run"], env["os"], env["filesystem"])
    validate([(r["trial"],r["workload"],r["clients"],r["groups"],r["variant"]) for r in runs])
    for r in runs:
        require(not r["errors"] and r["completed"] == 100, "call failure")
        if "analysis" in r:
            check_sync(r)
    for groups in (1, 2):
        for workload in ("uniform", "hot"):
            for clients in (1,4):
                for suffix in ("","0"):
                    def series(v):
                        return [r for r in runs if (r["groups"],r["clients"],r["workload"],r["variant"])
                                == (groups,clients,workload,v+suffix)]
                    b,c = series("B"),series("C")
                    def ratio(field):
                        return bounds(y[field]/x[field] for x,y in zip(b,c,strict=True))
                    print(groups, workload, clients, "C"+suffix, "ops",
                          *(median(x["ops_s"] for x in data) for data in (b,c)),
                          "ratio",ratio("ops_s"),"p99",
                          *(median(x["p99_us"] for x in data)/1000 for data in (b,c)),
                          "ratio",ratio("p99_us"))
    for v in ("B","C"):
        data = [r for r in runs if r["groups"] == 2 and r["variant"] == v]
        hosts = [h for r in data for h in r["analysis"]["hosts"]]
        print(v,"CPU per trial",bounds(sum(h["capture"]["cpu"] for h in r["analysis"]["hosts"])/1e6
                                       for r in data))
        for g in ("1","2"):
            print("group",g,"p99 turn gaps",bounds(h["group_turn_gap"][g]["p99"]/1e6 for h in hosts))
        for group in (1,2):
            print("group",group,"worst call",bounds(max(s[4] for s in r["samples"]
                  if s[1]==group)/1000 for r in data))
            print("group",group,"maximum turn gap",max(h["group_turn_gap"][str(group)]["maximum"]
                                                      for h in hosts)/1e6)
        for k in ("encode","stage","write","file_sync","close","rename","directory_sync"):
            print(k,"per-trial total",bounds(r["analysis"]["durations"][k]["total"]/1e6 for r in data))
        print("heartbeat lateness",bounds(h["detail"]["heartbeat_lateness"]["maximum"]/1e6
                                         for h in hosts if h["detail"]["heartbeat_lateness"]["n"]))
        print("syncs",sum(r["fsync_count"] for r in data),"publications",
              sum(h["capture"]["hist"]["publish"]["n"] for h in hosts),
              "measured",sum(h["publish_count"] for h in hosts),
              "adjacent",sum(h["adjacent_1ms"] for h in hosts))
        print("publication fraction",bounds(sum(h["exclusive"]["publication"]
              for h in r["analysis"]["hosts"])/(3000*r["elapsed_us"]) for r in data))
        print("dispatch+residual fraction",bounds(sum(h["exclusive"]["dispatch"]+h["exclusive"]["residual"]
              for h in r["analysis"]["hosts"])/(3000*r["elapsed_us"]) for r in data))
        print("idle ticks", [sum(h["idle_cpu_ticks"] for h in r["hosts"]) for r in rows[97:] if r["variant"] == v])
        print("leaders", [[sorted({s[-1] for s in r["samples"] if s[1]==g}) for g in (1,2)] for r in data])


if __name__ == "__main__":
    main([json.loads(s) for s in Path(sys.argv[1]).read_text().splitlines()])
