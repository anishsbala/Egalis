# Execution record

[Issue #5](https://github.com/anishsbala/Egalis/issues/5) tracks this branch.
See [machine ledger](er.json) and [ADR 0002](adr/0002-raft.md).
Use git log with the task ID for the containing commit and record the reviewed
head in the next checkpoint to avoid a self-referential hash.

## ER-00 brief

Pin clean main, inventory source and tests, measure baseline, preserve legacy
work and establish the dependency gates without changing production code.
Control for scope creep with git diff --exit-code 32e0c85 -- CMakeLists.txt
include src tests .github. Require independent audit before advancing.

Remote and local main agreed. No tracking issue existed. PRs #1–4 cover
workflow, fast agreement and slow agreement. Dirty orchestration and milestone
12 worktrees were left untouched. Main had no AGENTS or workflow state.
Use the issue and this ledger for ER work. Native read-only protocol and
verification specialists supplied guard, migration and oracle designs.
Superpowers worktree and verification practices apply. No repo-upgrade skill
was located, so use the explicit audit, regression and independent review gates.

Windows uses CMake 3.31.6, Ninja, UCRT GCC 14.2 and an existing GoogleTest
prefix. Run AGENTS commands with -G Ninja, -DCMAKE_COMPILE_WARNING_AS_ERROR=ON,
-DCMAKE_CXX_COMPILER=g++.exe, -DCMAKE_MAKE_PROGRAM pointing to Ninja,
-DCMAKE_PREFIX_PATH pointing to the dependency prefix and sanitizers OFF.
Linux sanitizer runs use CI because Windows CMake rejects that option.
GitHub declined a retry of 38812760706 due to age. Pushing the same commit
to the isolated branch triggered [baseline CI](https://github.com/anishsbala/Egalis/actions/runs/52606787634).
All six configurations passed 122/122. Local configure, build and test each exited 0 in Debug and Release. JUnit files are build/Debug/Debug.xml and build/Release/Release.xml. All four CI jobs succeeded with counts checked in their logs.

Immediately after git worktree add, git status -sb returned only
`## feat/egalis-raft` at 32e0c855d96af7154872d9e27352d2c7d3219005.
The independent audit confirmed counts and scope and requested explicit
command bindings and the initial clean status. The local invocation follows.

```powershell
$toolsRoot='C:/Coding Projects/Egalis/build/tooling'
$env:Path="C:/msys64/ucrt64/bin;$toolsRoot/cmake/data/bin;$env:Path"
$prefix='C:/Coding Projects/Egalis/build/history-preparation/a08bcd44afc749c398271347550bcace/dependency-prefix'

cmake --version
g++ --version
Test-Path $prefix
foreach($config in 'Debug','Release'){
    cmake -S . -B build/$config -G Ninja "-DCMAKE_BUILD_TYPE=$config" -DCMAKE_COMPILE_WARNING_AS_ERROR=ON -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe "-DCMAKE_MAKE_PROGRAM=$toolsRoot/bin/ninja.exe" "-DCMAKE_PREFIX_PATH=$prefix" -DEGALIS_ENABLE_SANITIZERS=OFF
    if($LASTEXITCODE){exit $LASTEXITCODE}
    cmake --build build/$config --parallel 2 > build/$config-build.log
    if($LASTEXITCODE){Get-Content build/$config-build.log -Tail 15;exit 1}
    ctest --test-dir build/$config --output-on-failure --no-tests=error --output-junit "$config.xml" | Select-Object -Last 6
    if($LASTEXITCODE){exit $LASTEXITCODE}
}
```

## ER-01 brief

ER-00 passed review after one documentation fix at 316cabe.
[Draft PR](https://github.com/anishsbala/Egalis/pull/6) remains open.
Model fixed voters, term changes, votes, append, commit, apply and delayed
traffic. Check historical election safety, log matching, leader completeness,
commit monotonicity and application safety. Require a double-vote counterexample
in an isolated copy, clean exhaustive runs, reachability witnesses and fresh
independent review of both contract and oracle. No C++ changes at this gate.

[Model report](../model/README.md) records clean runs and the minimized
double-vote trace. Early TLC harness errors (exit 150, tuple token spacing
then module path) were corrected before measurement. The final runner
exited 0. Both local suites passed 122/122 again. Independent model review
passed with two notes. The stale witness only demonstrates a queued message,
so require a concrete suffix repair test in ER-02. Probe counts and times
are retained in er.json. Await exact revision Linux CI.

ER-01 passed both [PR](https://github.com/anishsbala/Egalis/actions/runs/52608324420)
and [push](https://github.com/anishsbala/Egalis/actions/runs/52608316034)
checks at 6886cf5, including TLC. CI warned about the Node 20 action runtime.

## ER-02 brief

Base 6886cf578b8cc9a24b3d558b61b06a96bdc0a5fe. Implement the Figure 2
contract in model/README.md with a separate egalis_raft target, preserving
the three legacy test executables. Use the same deterministic transitions
for simulated and later live traffic. Define group-scoped typed envelopes,
canonical 3/5 voters, checked increments, timer generations and injected
election jitter. Exclude self traffic. Fence higher terms before checking
response correlation. Preserve match and reject stale failure probes.
Test actual suffix repair and a delayed heartbeat at a shorter prefix.
Use a persistence boundary with no dependent effects released until success.
Serialized synchronous completion is allowed to simplify ordering and
eliminate forgotten asynchronous writes. No disk durability claim.

Start red. Require direct deterministic 3/5 voter regressions including
minority isolation and healed stabilization, prior-term majority followed
by indirect commit, committed prefix protection, term changes, split votes,
delayed responses, invalid identities and persistence errors. Record the
handler/test mapping and run legacy and new Debug/Release suites, fresh
independent review and exact-revision sanitizer CI before ER-03.

[Core mapping](raft-core.md) records the synchronous persistence choice.
Waiting for an outstanding range across heartbeats avoids starving slow peers.
The inert step failed seven tests. Replacing pending probes unconditionally
failed RoundTripLongerThanHeartbeat. Restoring the guard passed all ten
targeted tests. Both local suites passed 132/132. Independent core review
requested a delayed grant, prefix and apply observers, timer refresh check
and current mapping. Recheck passed after those changes. The same ER-00
commands passed 133/133 in both configurations. No disk or KV success claim.

ER-02 passed [PR](https://github.com/anishsbala/Egalis/actions/runs/52610040347)
and [push](https://github.com/anishsbala/Egalis/actions/runs/52610033316)
checks at b240f4c. Both ran all four Linux builds and the TLC gate.

## ER-03 verification plan

Keep one actual Raft implementation. Share scheduler, random, trace and KV
sources across targets. Version the run manifest separately from the existing
trace codec. Include source revision and reproduction command, initial
membership and group, workload, logical event order, observed messages,
actual fault and timeout choices, stop reason and pending queue. Check all
decisions consumed. Enforce an event ceiling and require progress after
fair healing. Minimize by deleting decisions only if the same invariant
and signature still fail. Preserve a failing fixture and replay it twice.

Observe immutable term winners, decision certificates, committed prefixes,
applied commands and comparable KV states by group after each event. Mutate
a copy of an observation to verify detection. Exercise 3 and 5 voters,
targeted schedules, bounded reorderings and 32 seeded runs. Report events,
fault coverage, per-seed progress and first failure. Never infer progress
from queue exhaustion.

Build a sequential oracle independent of kv::StateMachine. Validate stable
identities and payload consistency before splitting by key. A retry is one
logical operation from earliest possible invocation through first definitive
response. Check subsequent replies agree. Exclude known pre-admission
rejections. Allow pending or outcome-unknown operations to take effect
once or be omitted. Enforce real-time order using recorded event sequence.
Memoize remaining operations and optional current value. Exhausted budget
returns unknown. Tests must reject impossible read after ordered PUT,
two successful concurrent absent CAS operations, lost empty value, wrong
prior value on failed CAS and retry reapplication following intervening PUT.
Include valid uncertain and concurrent histories. Require independent
review of all oracle and replay logic.

ER-03A covers replicated application semantics and the independent history
checker. ER-03B covers simulation, client traffic, replay and exploration.
Both are required before ER-04.

### ER-03A

[Application and checker](raft-client.md) use separate implementations.
The inert application and always-valid oracle failed all ten initial tests.
A capacity test then caught a pending invocation at the largest timestamp
being treated as absent. Use optional invocation metadata instead of a
sentinel. Independent review confirmed the repair and reran all 11 tests.
Both local builds passed 144/144. Include a PUT retry after an intervening
write in ER-03B per review. ER-03 remains open until integrated verification.

### ER-03B

[Simulation record](raft-simulation.md) includes replay and measured coverage.
The initial inert harness failed four tests. Two fixture tests initially lacked
the generated trace. A separate regression caught missing checks for delayed
decisions. Review exposed a gap between the random fault window and client
traffic. Every schedule now faults a nonempty Append. The revised corpus
completed 24,892 events. Independent recheck passed both verdicts. Both local
suites passed 151/151. The trace embeds the configure-time base revision.

ER-03 passed [PR](https://github.com/anishsbala/Egalis/actions/runs/52612546372)
and [push](https://github.com/anishsbala/Egalis/actions/runs/52612536015)
at 6a45adf. All four Linux jobs and TLC succeeded.

## ER-04 brief

Native recovery design review recommends persisting commit changes even
on empty appends and fencing outstanding probes across compaction.
ER-04A adds checked recovery from a persistent image, ordered replay of
committed entries, KV and dedup snapshots, safe local compaction and
single bounded InstallSnapshot. Test reconstruction and lagging followers
under simulated store failures, stale replies, uncommitted suffix replacement
and leader changes. ER-04B implements the versioned checksummed WAL, bounded
codec, identity checks and filesystem publication. Require actual Linux
crash cuts and restart history fixtures. Prefer atomic full-image WAL
replacement for simplicity, with snapshot bytes flushed before pruning.
Acknowledge only after file and directory sync. Fail closed on any ambiguous
publication. No power-loss guarantees beyond stated filesystem assumptions.

### ER-04A

[Recovery contract](raft-recovery.md) includes commit-only persistence
after the old core released effects despite simulated storage failure.
Review found a lost acknowledgement followed by follower compaction could
stall replication permanently. Two regressions failed before boundary-aware
repair. Snapshot simulation then exposed the numeric field count limit.
Use length-prefixed trace detail and retain the existing size bound.
Independent recheck passed, 8/8 focused tests and 159/159 in both builds.
Real filesystem verification remains pending.

### ER-04B

[ADR 0003](adr/0003-raft-wal.md) defines the Linux file protocol. The
codec control failed before implementation. Both Windows builds passed
161/161. Review passed with caveats on real writeback error quarantine
and memory amplification, now documented. Enforce deployment resource
limits for process tests. Require affirmative evidence that all four
Linux WAL tests executed before moving to real networking.

[Push CI](https://github.com/anishsbala/Egalis/actions/runs/52615783292)
at e035932 passed 165/165 on all four builds. Each executed IdentityLockAndDamage,
SyncErrorsStopWithoutEffects, CrashBoundaries and ApplicationCrashTurnoverCatchupAndRetry.
[PR CI](https://github.com/anishsbala/Egalis/actions/runs/52615791884) passed
at the same revision. Scope is process exit and injected failures on a healthy filesystem.

## ER-05 brief

Use the same Core, Wal, Application and bounded codec for trusted Linux
loopback traffic. Implement typed versioned messages and explicit framing,
bounded nonblocking I/O and timers, reconnect and shutdown, client retry
and unknown outcomes. Limit resources including cached results on replay.
No public service. Provide CLI and repeatable 3/5-node examples. In Linux CI
isolate processes and directories, verify malformed frames, leader kill,
minority stall, majority recovery, catchup and durable retry with actual
history records checked by the ER-03 oracle. Keep all prior gates.

Resumed at e035932 after an agent usage interruption. The local and draft
heads agreed and issue #5 was checked through ER-04. Added a separate Linux
Release job for process integration with a required CTest label and the
remaining Release tests. The Debug matrix still runs the complete suite.

ER-05 at 4f38900 passed [PR CI](https://github.com/anishsbala/Egalis/actions/runs/52659621063) and [push CI](https://github.com/anishsbala/Egalis/actions/runs/52659614809).
Linux Debug and Release passed all 170 checks, including 25-attempt histories on 3 and 5 real processes. Trusted loopback and capacity limits apply.

## ER-06 static Multi-Raft brief

Use two fixed ranges split at unsigned first byte 0x6d (empty left).
Host both in each process. Bind layout to wire and WAL, check client and
replication keys, separate timers and bounded queues. Alternate bounded
poll turns, assuming completing storage. Prove isolation with different
leaders, stalled group, host restart and independent histories in actual
processes and deterministic schedules. Preserve single-group behavior.

ER-06 at a789902 passed [PR CI](https://github.com/anishsbala/Egalis/actions/runs/52661216010) and [push CI](https://github.com/anishsbala/Egalis/actions/runs/52661209344).
Linux verified 176/176, distinct leaders, group 2 progress during a group 1 stall and a 13-attempt recovery history.

## ER-07 performance and quality evidence

Measure Linux Release on three loopback processes, one versus two groups,
identical fixed operation streams for uniform and hot keys, concurrency,
payload, warmup, repeated trials, configured storage and per-group balance.
Collect raw results and environment, client and server phase costs, full
distributions and errors. Profile before any optimization. Separate runner
variability from engine behavior. Keep benchmark output out of runtime code.

### ER-07 measurement receipt

At 90cf5d8 [push](https://github.com/anishsbala/Egalis/actions/runs/52662376142)
and [PR](https://github.com/anishsbala/Egalis/actions/runs/52662384930)
passed the full Linux matrix. Release passed both integration tests plus
174 others. Each Debug configuration passed 176. A separate Clang TSan
four-worker uniform split trial completed. Usage exhaustion interrupted
export after CI. Resumed against the same logs without repeating the runs.
Independent results review reconciled all 25 records. The validator rejected
altered throughput, percentile and completion count. See the [measured
baseline](../bench/results.md) for scope and the decision to defer optimization.

## ER-08 final review and retrospective

Review the complete change since 32e0c85 against the safety and API
contracts, reconcile findings, then verify the exact candidate with the
full matrix. The final containing SHA and its own checks belong in the
draft PR receipt to avoid a self-referential commit. The machine ledger
records each preceding feature-only unit under contributions.units.

### Contribution inventory at the addendum checkpoint

The owner preference applies prospectively after 90cf5d8. The live default
branch matched the audited base. It contains 14 distinct non-merge changes
from the build harness through PreAccept replay. At resumption the Raft
branch added ten. The validation report at 1fea6ba adds one more. All
eleven showed + in git cherry against main and the local milestone 12 tip.
Count each purpose once. No merges, copied branches or tags add credit.

| Prior source | Evidence and eligibility |
|---|---|
| Historical design on main | docs/design.md blob 1ec460a8701561efc8499c1e67d3f5b6f2f95e60, last changed there by cdd8ef48ce2dd692ef48aaa35daa730cc6ae7444. Already in ancestry. Original research date unknown. The historical README describes reconstructed metadata. |
| Separate agreement work | Slow agreement tests at 927d1c837f867998dc3e9c85056406722080886c and visibility checks at 58e85b9eea27fdccb895997f5aaf8db0247b55e2. The latter branch adds ten non-merge objects beyond main, excluded here. Recorded author dates July 16, 2026, original dates unverified. Different protocol, no import authorized. |
| Orchestration worktree | Local workflow tip 6a09a44512083269b3a7649d2eb7929a828d4a66 and uncommitted changes remained untouched. Original work dates unknown. Excluded and subject to separate approval and conflict review. |

The 280 planning reference exceeds the observed history because these gates
group implementation, tests and contracts into cohesive review units.
The earlier portfolio estimates for other repositories were not used for
credit. No work was recovered, backdated, split retrospectively or merged.

### Timing and review evidence

Elapsed wall intervals from goal creation through the later CI update for
each gate were 6m22s, 5m19s, 9m57s, 14m55s and 18m58s for ER-00 to ER-04.
ER-05 elapsed 4h46m06s including a usage interruption of over four hours.
ER-06 took 11m34s and the ER-07 measurement checkpoint took 8m38s.
These timestamps include CI waits. Another usage interruption delayed export
until after 07:46 UTC. No routine owner milestone decisions intervened.

The simulator ran 24,892 events in the 1.352-second Debug Explore test
(about 18,400 events/s on this machine, including test overhead). The
history capacity and lost-acknowledgement regressions demonstrate defects
caught before merge. Recovery needed one substantive review repair. Other
review follow-ups improved documentation, fault coverage and assertions.
There is no controlled single-agent comparison or reliable cost figure.
Future work could isolate polling cost in paired trials. Membership changes,
rebalancing and optimized reads remain outside the approved scope.

### Whole-branch review

Independent reviewers final_safety and final_system examined 32e0c85
through 1fea6ba and passed specification and quality with no open blocking
findings. Both identified stale application guidance. The guide now
requires snapshot restoration before consuming the committed suffix.
The model stale-message witness does not demonstrate truncation. The
separate direct and simulated repair tests check that behavior.

Use the [draft receipt](https://github.com/anishsbala/Egalis/pull/6)
for the exact final revision, its verification status and contribution
count including the containing commit. Owner review and merge are separate.
