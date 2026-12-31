# V2 contribution plan

Each row proposes one independently reviewed commit with its regression.
Implementation paths without directories refer to src/raft and corresponding
headers. CI means .github/workflows/ci.yml. A named gate requires its last
accepted row. The ER-10C decision can remain deferred without authorizing
storage batching. Model and negative-control changes precede protocol edits.
Apply the Section 6 matrix at each gate, retaining every reference mode.
This is a plan, not a claim of acceptance.

64 candidate units include one conditional lease implementation.
The initial range is 63–64 if other gates pass, leaving 189–190 of 253
additional contributions unallocated. Recount at each gate including any
independently meaningful repairs. Do not split coupled tests from fixes
or add scope to close this gap.

| ID | Depends on | Expected files | Purpose and commit boundary | Invariant | Required evidence |
|---|---|---|---|---|---|
| ER-10A.1 | merge | AGENTS.md, docs/v2* | Verify merge, scope, baseline and inventory | Count unique patches once | Git ancestry, suite counts, overlap |
| ER-10A.2 | previous row | bench/observe*, tests/unit | Bound event capture, calibrate clocks and histogram tails | No hot-path allocation or silent loss | Overflow, calibration, errno and clock controls |
| ER-10A.3 | previous row | CMakeLists.txt, bench/ | Build isolated B and B+ variants | Exactly one instrumented WAL, no production hooks | Symbol and link-map assertions |
| ER-10A.4 | previous row | loopback.cpp, bench/ | Measure polls, turns, deadlines and dispatch | Separate client waits and thread time | Timeout, readiness, EINTR and expiry fixtures |
| ER-10A.5 | previous row | wal.cpp, bench/ | Profile publication stages and bytes | No release before durable sync | File vs directory and partial-write controls |
| ER-10A.6 | previous row | loopback.cpp, bench/ | Profile transition, application and load | Separate nested time, retry and drops | Compaction, restore and connection tests |
| ER-10A.7 | previous row | bench/, loopback.cpp | Correlate decisive quorum requests | No double-counted followers | Out-of-order, missing, retransmit joins |
| ER-10A.8 | previous row | bench/, loopback.cpp | Observe opposite readiness in B+ | No dispatch or stale descriptor attribution | Generation reuse, simultaneous readiness, censoring |
| ER-10A.9a | previous row | bench/capture.hpp, benchmark.cpp, tests/unit | Bind worker-local buffers and export after completion | No racing writers, no partial traces accepted | Worker isolation, loss, output failure and TSan |
| ER-10A.9b | previous row | bench/*.py | Clip phases and reconcile exclusive time | Reject missing or nested charges | Synthetic traces, byte and duration reconciliation |
| ER-10A.10 | previous row | bench/, CI | Counterbalance A/B/B+ and load diagnostics | Same workload and machine per comparison | 24 cells each, idle, asymmetric, saturated |
| ER-10A.10s | previous row | bench/saturation.py, tests and CI | Verify saturation of both independent admission budgets | No extrapolation from throughput alone | Both groups reject excess loopback admissions, CPU and storage per host |
| ER-10A.11 | previous row | bench/, docs/ | Rank causes and quantify observer distortion | No causal share from aggregates | Paired distributions, tails, uncertainty |
| ER-10B.1 | 10A | loopback.cpp, tests/unit | Calculate earliest absolute deadline | Bound shutdown and recompute after interruption | Rounding, expiry and slow service |
| ER-10B.2 | previous row | loopback.cpp, tests/simulation | Multiplex split readiness | Fence stale callbacks and rotate budgets | Socket reuse, saturation, isolation |
| ER-10B.3 | previous row | tests/simulation, CI | Exercise starvation and reconnect schedules | Due timers serviced under load | Churn, storms, shutdown, blocked group |
| ER-10B.4 | previous row | bench/, docs/ | Compare profiled and plain schedulers | Require benefit without safety or idle regression | Paired B/C, fairness, fsync per transition |
| ER-10B.4r | 10B.4 | bench/, CI | Replicate anomalous hot single control and audit comparison | Never pool across runs | 12 pairs in alternating order |
| ER-10B.5 | 10B.4r | CMakeLists.txt, bench/ | Decide whether to enable shared scheduling | Require independent evidence review | Matched data, control and production rerun |
| ER-10C.1 | 10B experiment | docs/adr, bench/ | Bound coalescing opportunity | No persistence batching without approval | Publish-cost bounds and owner decision |
| ER-10C.1r | 10C.1 | model/check.py, model/README.md, CI | Pin republished upstream artifact separately | Preserve historical verification | Digest mismatch rejection, class comparison, two clean bounded runs |
| ER-09A.1 | 10C report | model/, docs/adr | Model session windows and migration | Fence retired identities | Eviction mutant and compatibility matrix |
| ER-09A.2 | previous row | session.*, kv/command.hpp, CMakeLists.txt, tests/unit | Apply session lifecycle and acknowledgments in committed order | Monotone sequences, bounded result retention | Window races, original GET and CAS, allocation fault |
| ER-09A.2b | previous row | core.*, client.*, codec.*, wire.*, tests/unit | Replicate session entries in an explicitly selected profile | No silent downgrade, no application before persisted commit | Mixed profile rejection, lost replies, reelection and replay |
| ER-09A.3 | previous row | codec.*, wire.*, tests/unit | Version sessions and uncertainty | Reject stale intent after restart | Delayed duplicate, expiry and downgrade |
| ER-09A.4 | previous row | tests/support, tests/simulation | Extend independent history model | Carry pending outcomes through checkpoints | Invalid duplicate and timeout controls |
| ER-09A.4r | previous row | tests/simulation/multi_process.cpp, tests/unit/raft_test.cpp | Verify post-heal catch-up after an election | All members and reopened disk cover the fresh read | Reproduce lost commit notification, require current-term logged read and preserved write |
| ER-09A.5 | previous row | session.*, tests/support, tests/unit | Separate session action from WAL Open mode | Public types coexist without ODR conflict | Compile headers together and replay both formats |
| ER-09B.1 | 09A | model/, docs/adr | Specify segmented persistence ordering | Recovery preserves committed prefix | Crash-cut model and format fixtures |
| ER-09B.2 | previous row | codec.*, wal.*, tests/unit | Encode identity-bound term, vote, config and suffix changes | Fail closed on damage | Checksums, tail, incompatible identity |
| ER-09B.3 | previous row | wal.*, tests/unit | Rotate and sync segments under exclusive ownership | Persist before effects | Short write, disk full, sync failures |
| ER-09B.4 | previous row | tests/simulation, wal.* | Reconstruct from durable generations | Never replay uncommitted entries | Repeated process exits and reopen |
| ER-09C.1 | 09B | model/, docs/adr | Specify snapshot consistency and recovery | Same applied boundary for KV, sessions, membership | Stale install mutant |
| ER-09C.2a | previous row | session.*, codec.*, tests/unit | Capture and validate canonical application images | Retired identities and original results survive eviction | Round trips and malformed images |
| ER-09C.2b | previous row | core.*, client.*, segment.*, tests/unit | Compact absolute session prefixes and retain suffix | Restore before later apply and preserve term and vote | Committed boundary, rollback and suffix controls |
| ER-09C.2c | previous row | segmented_wal.*, tests/simulation | Publish durable generations before reclamation | One valid image survives every cut | Crash matrix for publication and interrupted cleanup |
| ER-09C.3 | previous row | core.*, wire.*, tests/simulation | Transfer bounded chunks and resume | Check offsets, identity and integrity | Duplicate, gap, interruption and suffix races |
| ER-09D.1 | 09C | core.*, wire.*, loopback.cpp | Separate absolute positions and admission budgets | Reserve protocol capacity and bound live data | 511/512/513 and lost reply |
| ER-09D.2 | previous row | tests/simulation, bench/ | Exercise sustained rollover | Safe leadership change and compaction | 10000 completions, high-water marks, amplification |
| ER-12.1 | 09D | model/, docs/adr | Specify complete static byte routing | No ownership migration | Gap and overlap controls |
| ER-12.2 | previous row | codec.*, wire.*, wal.* | Bind topology to durable and wire identities | Reject mismatched fingerprints | Restart and stale topology |
| ER-12.3 | previous row | loopback.*, tests/simulation | Schedule configurable groups | Bound independent queues | 1/2/4 groups, skew, stall, shared restart |
| ER-12.4 | previous row | loopback.*, wire.*, tests/unit | Retain peer sockets and parser state | Bound partial frames and queue pressure | Malformed frame, slow reader and overflow |
| ER-12.5 | previous row | loopback.*, tests/simulation | Fence connection lifecycle | Discard obsolete generations | Reconnect, duplicate dial, cancellation, shutdown |
| ER-12.6 | previous row | bench/, docs/ | Measure persistent vs one-shot | Equal durability | Matched latency and unrelated progress |
| ER-13.1 | 12 | model/, docs/adr | Model prospective votes | No term inflation from isolated nodes | Leader contact and freshness mutant |
| ER-13.2 | previous row | core.*, wire.*, tests/simulation | Introduce selectable PreVote | Preserve vote fences | Asymmetric rejoin and election churn |
| ER-13.3 | previous row | model/, docs/adr | Model recent quorum tracking | Count only distinct eligible peers | Stale confirmation mutant |
| ER-13.4 | previous row | core.*, tests/simulation | Step down on quorum loss | No read authority from recent contact | Pauses, partitions and stale replies |
| ER-14.1 | 13 | model/, docs/adr | Model bounded replication batches | Preserve current-term commitment | Old-term majority mutant |
| ER-14.2 | previous row | core.*, tests/simulation, bench/ | Bound batch delay, bytes and count | No storage coalescing | Independent quorum observer and comparison |
| ER-14.3 | previous row | model/, docs/adr | Model multiple probes | Monotone match across reordered ranges | Obsolete rejection mutant |
| ER-14.4 | previous row | core.*, wire.*, tests/simulation | Pipeline bounded ranges | Invalidate obsolete work | Duplicates, gaps, restart and snapshot |
| ER-14.5 | previous row | bench/, docs/ | Compare window sizes | Keep slower options disabled | Single-range control |
| ER-15.1 | 14 | model/, docs/adr | Define membership activation and transition phases | Both majorities required | Union-majority counterexample |
| ER-15.2 | previous row | codec.*, wal.*, tests/unit | Persist configuration history and incarnation | Restart retains active electorate | Interrupted transition recovery |
| ER-15.3 | previous row | core.*, tests/simulation | Catch up learners before promotion | Serialize membership requests | Lagging learner, conflict, replacement |
| ER-15.4 | previous row | core.*, wire.*, tests/simulation | Apply joint rules across election, replication and removal | Fence removed leader | 3↔5, partitions, leader loss per phase |
| ER-15.5 | previous row | tests/simulation, docs/ | Validate membership isolation | Preserve key ownership | Host crash, stale identities and other groups |
| ER-16.1 | 15 | model/, docs/adr | Specify versioned fresh reads and logged retries | No invented historical response | Stale context mutant |
| ER-16.2 | previous row | core.*, wire.*, tests/simulation | Gate ReadIndex on fresh quorum and applied barrier | Current-term commit, correct configuration | Lag, turnover and concurrent CAS |
| ER-16.3 | previous row | client.*, tests/support | Separate fresh API from historical retry | Logged requests retain prior results | Lost reply and independent history controls |
| ER-16.4 | previous row | model/, docs/adr | Assess optional lease assumptions | Default off and no overlapping authority | Clock jumps, pauses, drift and membership |
| ER-16.5 | previous row | core.*, tests/simulation | Conditionally fence lease renewal | Fail closed if assumptions unenforceable | Suspend, restart and fallback |
| ER-17.1 | 16 | docs/adr, CMakeLists.txt, transport | Select maintained TLS and identity contract | No silent downgrade | Issuer and endpoint controls |
| ER-17.2 | previous row | transport, tests/integration | Authenticate peers and admins | Bind role, incarnation and member | Wrong group, stale credential, expiry and rotation |
| ER-17.3 | previous row | transport, tests/integration | Bound client TLS lifecycle | No unverified fallback | Handshake stalls, missing and untrusted certificates |
| ER-17.4 | previous row | deploy/, tests/integration | Pin isolated Compose services and storage | No exposed service or shared data | Health, bootstrap, restart and shutdown |
| ER-17.5 | previous row | deploy/, bench/ | Exercise secured cluster | Preserve ownership and durable results | Failover, replacement and repeatable workload |
| ER-17.6 | previous row | transport, tests/unit | Add structured event logs | No keys, secrets or identity leakage | Redaction controls |
| ER-17.7 | previous row | transport, bench/ | Export bounded Prometheus metrics | No unbounded labels | Injected counts and telemetry overhead |
| ER-11.1 | 17 | README.md, docs/ | Document modes, diagrams and operational lifecycle | Claims match evidence | Clean quickstart, migration and cleanup |
| ER-11.2 | previous row | LICENSE, third-party notices | Confirm attribution and apply MIT to eligible code | Preserve separate rights | Source provenance review |
| ER-11.3 | previous row | docs/, CI | Audit exact candidate and hand off | No missing safety or owner decisions | Fresh independent reviews, full matrix and receipt |
