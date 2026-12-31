# ADR 0004 | Keep the synchronous durability boundary

ER-10C decision record. No cross-transition batching or asynchronous
persistence has been approved. Continue ER-09 with synchronous publication.

## Opportunity and limits

Use [the single-runner intervention](../../bench/er10b.md) and
`python3 -B bench/persistence_cost.py build/compare.jsonl`. Twelve profiled
split trials per build, 100 measured calls per trial. The windows exclude
warmup. Count starts in the window. Charge time clipped to the window,
including the portion of any earlier publication that overlapped it.
The denominator is three server threads times elapsed client wall time.

| Metric | B staggered waits | C shared wait |
|---|---:|---:|
| Publication starts | 5,266 | 4,600 |
| Same-host adjacent pairs within 1 ms | 1,337 | 4,372 |
| Publication time across hosts, seconds | 1.929 | 1.441 |
| Median host ms per 100 calls, summed across hosts | 156.907 | 125.254 |
| Median host time share [range] | 2.3% [1.5–7.8] | 44.2% [35.3–62.1] |

The denominator fell much faster than the numerator. For C the median trial
spent 59.084 aggregate host ms in file sync and 30.086 in directory sync
for calls starting in the window. Do not add those nested times to publication.
The extremes of removable publication cost under a hypothetical redesign are
zero and the entire measured charge (1.441 aggregate host seconds across
the 12 C trials). This is a bound on the existing charge only. It is neither
an achievable speedup nor a prediction of client latency. Extra waiting and
coordination could make performance worse.

The 1 ms cutoff is a sensitivity point. Pairs can overlap, involve different
groups, depend on prior replies or require separate directory barriers.
The trace does not show a backlog of jointly eligible durable states.
**Zero cross-transition writes can safely be combined under today's API.**
Each split host has one event thread. Core::step calls persist synchronously.
The next transition cannot enter the callback until the current one returns.
Waiting there for another call on this thread would deadlock. Returning true
before durability could release a vote, acknowledgment or result lost on crash.

## Decision reserved to the owner

Recommend retaining the existing boundary. A future experiment would need
explicit permission to change persistence completion semantics. It would
need a reviewed model of ordered per-group durable prefixes, immutable pending
images or records, bounded queues and backpressure, exact group/term/index
and incarnation matching for completions, rejection of stale completions,
and proof that no dependent effect escapes before its barrier. Specify crash
recovery for every partial batch, poison affected owners on uncertainty and
test failure before and after each write, sync, manifest and response.
Preserve independent group isolation and test shutdown with pending work.
No such design is selected here. Replication batching remains a separate gate.
