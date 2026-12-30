# ER-10B intervention

Use build/er10_profile and build/er10_reactor as B and C. Use build/er10_raw
and build/er10_raw_reactor as B0 and C0. Within each pair only the
EGALIS_SHARED_WAIT flag differs. The original single-group turn remains the
negative control. Reuse ER07 requests, release and collection for every build.
Measure on one runner with three repetitions and flipped order. Keep failed
comparisons and do not pool runners. Report paired medians and ranges, p99,
group turn gaps, timer lateness, total CPU, idle ticks, operation errors,
sync counts and leadership placement. Combine dispatch with residual when
comparing preparation overhead because shared snapshot construction falls
outside either group's dispatch. Inspect all storage stages independently.

Require consistent split throughput improvement across both workloads at
both client levels with and without profiling. Inspect tail and per-group
progress for regressions. Check observed idle CPU against tick resolution
and repeat before deciding if a difference looks material. A single noisy
pair cannot justify rollout. Any safety, durability, shutdown, or starvation
failure blocks acceptance. Leave the default unchanged until evidence review.

Progress assumes scheduling of the host, eventual return from each synchronous
storage call and finite callbacks. Each poll can visit at most 98 descriptors.
One pass handles at most eight channel callbacks and one accept per group,
rotates the leading group and moves serviced survivors behind unserved peers.
A due timer takes priority when a group is visited. No reactor can bound
shutdown latency during an unbounded synchronous write or fsync.

## Decision at ER-10B.5

Enable shared polling for Linux split hosts. Use
`-DEGALIS_SHARED_SPLIT_WAIT=OFF` to select the prior scheduler. The normal
single-group path still calls turn(10). The candidate also gives each
connection a generation, which adds a counter increment and changes layout
even for one group. Preserve A, B and the two raw comparisons separately.

[Run 52809705108](https://github.com/anishsbala/Egalis/actions/runs/52809705108)
measured df0df532ea2ec4ee5b0ddf4ea2a927bd1d2eb6df. The first of 103 JSONL
records contains flags, hardware, binary hashes and environment. Next are
96 trials, then six idle records. Each trial completed 100 calls without
error. All 24 split pairs improved throughput. The table gives median paired
C/B ratios with minimum and maximum. Tails are median trial p99 in ms.
Leader placement varied and three pairs provide limited precision.

| Load | Profiled ratio | Raw ratio | Raw p99 B0 → C0 |
|---|---:|---:|---:|
| uniform 1 | 28.28 [27.34,42.47] | 29.55 [24.68,44.22] | 46.97 → 1.57 |
| uniform 4 | 8.24 [7.76,9.15] | 9.89 [5.77,10.84] | 83.70 → 4.91 |
| hot 1 | 34.09 [23.69,38.26] | 33.14 [23.88,35.52] | 51.82 → 1.71 |
| hot 4 | 21.92 [21.46,22.98] | 25.57 [23.55,28.27] | 104.04 → 4.39 |

Across the 12 profiled split runs per scheduler the worst observed turn
intervals for groups 1 and 2 went from 10.75/10.82 ms to 1.93/1.94 ms.
Maximum measured heartbeat lateness went from 9.98 to 0.89 ms. Worst calls
per group went from 107.10/88.72 to 5.15/6.11 ms. All 50/50 and 90/10
splits completed. Median full-capture aggregate host CPU fell from 133.49
to 86.94 ms per run. The two-second idle controls used 3/4/2 aggregate
ticks for B and 3/1/2 for C at 100 Hz. The spread overlaps and the clock
is too coarse to infer a small idle improvement.

B and C recorded 6,090 and 5,258 transition publications respectively.
Every publication retained its file and directory sync. Six fresh group
directories per trial each add a bootstrap publication and parent sync.
Thus 2 × publications + 216 gives 12,396 and 10,732 wrapped sync calls.
Publication counts depend on elections, heartbeat and replication progress
and which updates share a Core transition. Fewer sync calls here do not
represent a change to durable release ordering.

### Negative control

The first run's hot single-group raw one-client control lost 6.3–7.0%
throughput in three pairs. We withheld rollout and used [a separate
replication](https://github.com/anishsbala/Egalis/actions/runs/52811149257)
at efcf66d with six pairs per order. C0 won six of twelve. Median throughput
ratio was 0.992 and median p99 ratio was 1.025 (1.024 and 1.026 by order).
The earlier magnitude did not recur. A smaller tail penalty remains plausible.
Keep these results separate. No single-group performance gain is claimed.

The [first PR attempt](https://github.com/anishsbala/Egalis/actions/runs/52811161038/attempts/1)
rejected B+ timing after group 2 changed leaders. The error combined duplicate
and inverted timings. The exact records were temporary, so the trigger is
unknown. No race report was observed. Synthetic rejection cases are in
test_er07.py. The unchanged second attempt completed A, B+ and C under TSan.

### Reproduce

    gh run view 52809705108 --log > build/compare-ci.log
    python -B bench/compare_waits.py build/compare-ci.log > build/compare.jsonl
    python -B bench/wait_report.py build/compare.jsonl
    gh run view 52811149257 --log > build/repeat-ci.log

Search the last log for ER10CONTROL. To repeat locally on Linux, build all
Release targets using the CI configuration, then run bench/compare_waits.py
without arguments and bench/repeat_single.py in separate invocations. Export
each run separately. The complete raw and profiled ratios, leadership
placements, per-stage totals, publication shares, turn gaps and idle ticks
can be recomputed with wait_report.py. CI reruns both raw smoke controls
and checks the production process path on every push.
