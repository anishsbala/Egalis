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
