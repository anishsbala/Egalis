# ER-10A | Where split hosts spend time

Test a single readiness wait next. The split host frequently slept in one group's
poll with pending work on the other. This is evidence for a scheduling experiment.
It does not quantify the throughput that a different scheduler will recover.

## Reproduce

[Matched run 52802741747](https://github.com/anishsbala/Egalis/actions/runs/52802741747)
used 7503de9c1cb4825ea134163a060c6629bd6e7b16 on one Ubuntu 24.04.5 Linux
runner, Intel Xeon 6975P-C, ext2/ext3 as reported by stat, GCC 13.3 Release
-O3 -DNDEBUG, steady clock resolution 1 ns. The cgroup quota files queried
were absent. Available CPU and cache state were uncontrolled. Fresh processes,
ports and WALs per cell. No comparison with older hardware.

    gh run view 52802741747 --log > build/matrix-ci.log
    python -B bench/matrix.py build/matrix-ci.log > build/matrix.jsonl
    python -B bench/paired.py build/matrix.jsonl
    python -B -m unittest discover -s bench -p "test_*.py"

The export has 78 records. The first holds provenance, binary hashes and flags.
The next 72 hold the raw ER07 samples, leaders, phase durations, and where enabled
the profile summaries and complete sampled joins. The last five cover idle,
asymmetric and increasing load. The log contains compressed chunks with run,
attempt and SHA. Keep a local copy before Actions retention expires. Temporary
event streams are analyzed locally on the runner before deletion. To repeat,
build Linux Release with Unix Makefiles as in CI, then run
`python3 -B bench/matrix.py > build/new.log` and extract that log separately.

## Paired comparisons

A is the original benchmark, B the profiled split-capable binary and B+ the
passive diagnostic. Each has three repetitions of eight cells, three voters,
32-byte values and seed 707. Each cell uses 12 warmups then 50 GET, 30 PUT
and 20 CAS. All 7,200 measured calls completed. A counts false CAS as completed
without exporting the outcome. B observed 92 false CAS for one group and 93
for two across 240 CAS per layout. The offered sequence is identical, while
the interleaving, outcomes and leader placement can vary.

Medians across three repetitions. Rates are calls/s and tails are per-trial
p99 milliseconds. Ratios use paired trials before taking medians. Brackets
show min and max. See paired.py for every variant's rates of change and ranges.

| Load / clients | A single → split | A p99 single → split | A split/single | Split B/A | Split B+/B |
|---|---:|---:|---:|---:|---:|
| uniform 1 | 831 → 31 | 1.77 → 47.07 | .046 [.036,.047] | .782 [.769,.895] | 1.006 [.980,1.049] |
| uniform 4 | 1387 → 186 | 4.13 → 75.52 | .128 [.113,.220] | .965 [.508,1.061] | .893 [.764,1.434] |
| hot 1 | 847 → 24 | 1.70 → 61.69 | .028 [.028,.032] | 1.053 [.839,1.318] | 1.065 [.694,1.168] |
| hot 4 | 1380 → 69 | 3.63 → 93.55 | .049 [.047,.052] | .990 [.805,1.076] | .996 [.976,1.095] |

All 12 A pairs lost throughput. Profiling overhead is material, particularly
uniform one-client B. Direct B+ probe spans consumed at most 0.158% of combined
host time by start-time inclusion. Overall perturbation can be larger. The
uniform four-client ratios are noisy and the overhead estimates inconclusive.
Three trials cannot establish small effects or a precise causal percentage.

## Ranked explanations

| Rank | Evidence for | Evidence against or missing |
|---|---|---|
| 1. Alternating waits | B+ measured opposite readiness overlapping 35.6–70.7% of combined split host time. Split B median queue-to-send and acknowledgment-to-send were 5.079 and 5.082 ms versus 0.017 and 0.017 ms single. | A positive sample cannot date onset. Readiness can lapse. A matched scheduler intervention is still required. |
| 2. Peer transport and leader search | Return transit plus service median 4.589 ms split vs 0.004 ms single. Up to 300 attempts per 100 measured calls. | Median attempts 205 split vs 200 single. Transit includes time until the receiving Core runs. Kernel, connection and scheduling contributions remain entangled. |
| 3. Synchronous publication | B median single-host publication shares by cell span 36.9–48.6%. A publish blocks both groups on a split host. | Split medians only 1.8–7.0%. Joined follower publication medians 0.348 ms single and 0.349 ms split. Leader commit publication 0.320 vs 0.317 ms. |
| 4. CPU, connection churn and other work | Each peer frame requires socket work. OS descheduling may extend any measured interval. | B split poll medians span 91.3–97.7%. No measured B split peer drops. No kernel scheduler trace, so run-queue delay is unresolved. |

Host percentages divide by three times the measured wall window. Each thread
is clipped independently to the client release and last join. Debit nested
publication once, outside exclusive Core. Dispatch includes remaining turn
work. B split residual was below 0.018% in every trial. This residual measures
unassigned time outside charged spans, not all unknown causes. Wait overlap
counts each real poll once, conditional on continued readiness and a matching
descriptor generation and interest at service. Delay and onset observations
retain their full lengths for intersecting polls. Error flags, late arrivals
and missing endpoints are unresolved. Clock reads bracket the actual calls.

B joined 821/1,200 single and 729/1,200 split decisions across the four loads.
Median proposal to durable Core completion was 1.167 vs 16.000 ms. Only the
decisive follower contributes. Stage medians need not sum to path medians.
The largest outbound or acknowledgment queue ages among those joins were
0.571 ms single and 5.610 ms split. These exclude unresolved attempts.
Repeated probes, missing stages and timestamp overlaps were censored. The
four-client hot split cell yielded only 69/300 joins. Selection bias precludes
extrapolating path fractions to all requests. Client end-to-end tails above
include all measured calls.

## Diagnostics

Idle B used 0.02 aggregate CPU seconds at 10 ms tick resolution and wrote zero
bytes inside the two-second window. Asymmetric B (90/10, four clients)
completed 61.72 calls/s, with 126.26 aggregate host CPU ms and 1,956,348
staged bytes over the full captures including startup and shutdown. The
uniform diagnostic at one, two and four clients reached 29.57, 75.68 and
261.72 calls/s. No throughput plateau was established.

[Admission run 52804120246](https://github.com/anishsbala/Egalis/actions/runs/52804120246)
at d7946ed is separate. Search the log for ER10SAT. In a 0.720 s interval,
both groups on all three nodes hit admission limits. Drops per node were
16/8, 9/15 and 15/15. Aggregate host CPU was two 10 ms ticks. One 136-byte
write, one file sync and one directory sync occurred. This establishes
connection saturation within the window, without assuming simultaneity or
inferring a disk or application throughput limit. No data from that runner
enters the paired comparisons.
