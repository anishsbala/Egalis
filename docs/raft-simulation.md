# ER-03B deterministic Raft simulation

Build with [the Windows setup](er.md) or the standard Linux CMake
configuration. From the repository root run

    cmake --build build/Debug --target egalis_raft_sim_tests --parallel 2
    ctest --test-dir build/Debug -R '^RaftSimulation\.' --no-tests=error -V

The [runner](../tests/support/raft_sim.cpp) calls the same Core::step as
the [direct tests](../tests/unit/raft_test.cpp). Each voter synchronously
copies its persistent image in memory, schedules replacement timers
(leaving stale generations in the queue), applies the committed batch in
order and schedules owned messages. Equal logical times use insertion
order. There are no sleeps, restarts, disk writes by voters or live RPCs.

## Schedules and acceptance

[Explore](../tests/simulation/raft_test.cpp) enumerates 16 ordered pairs
of overrides on the first two sends for each of three and five voters.
The alphabet is n (one tick), l (nine ticks), d (one plus a second copy
at three ticks) and x (drop). Seed zero fixes jitter at twice the
zero-based voter position. Seeds 1 through 32 alternate three and five
voters, draw jitter from 0 through 9 and sample nnnnnldx before tick 35.
Every run also draws one of ldx on the first unblocked nonempty append.

From tick 60, wait for a sole leader and matching terms. Isolate it in
both directions, submit PUT orphan and record an unknown outcome five
ticks later. Require a replacement leader and successful PUT x=first on
the majority. Heal, race two absent CAS operations on y, write x=later,
retry the first PUT with its original identity and replicate GET x.
Each invocation and response gets a distinct sequence even at equal
ticks. Only a matching local application may answer a waiting request.
Require six completions, actual suffix repair, all voters applied through
six with identical logs, orphan absent, x=later and a valid independent
[history check](raft-client.md). Empty queue, unknown verdict, 5,000
events without progress or reaching tick 300 fail the run.

After each transition check persisted state, monotonic term and vote,
distinct vote witnesses, historical winners, log matching, leader
append-only behavior and committed prefixes. Each advancing leader
needs a majority of matching persisted prefixes supported by replication
progress and a current-term end entry. Save decision prefixes and
election logs by term. Check both arrival orders, including a delayed
decision after a higher-term election. Verify each applied command
against the certified log and compare KV and retry tables at equal
indexes only. Each run owns one group and its own observers.

Windows Debug exploration completed 64/64 in 24,892 events with 223
campaigns, 129 elections, 305 delays, 278 drops, 287 duplications,
2,646 partition discards and 64 suffix replacements. Of the 64
nonempty append faults, 35 delayed, 15 dropped and 14 duplicated.
Verbose CTest logs include each seed, overrides, count and stop reason.
These are bounded examples with a fixed workload and fair healing.
They establish neither general liveness nor durable recovery.

## Trace and negative controls

Explore stops at the first failing run and writes first-failure.trace
in the test working directory. Use an absolute path in RAFT_REPLAY.
For example, in PowerShell

    $env:RAFT_REPLAY=(Resolve-Path tests/simulation/raft_failure.trace).Path
    build/Debug/egalis_raft_sim_tests.exe --gtest_filter=RaftSimulation.ReplayFile
    Remove-Item Env:RAFT_REPLAY

ReplayFile tests exact reproduction, including a recorded failure.
With no environment override it uses the checked-in fixture.
EGALIS_TRACE v2 stores generator version 1 and seed. The first configured
row has manifest version 1, voter count, event and tick ceilings,
mutant flag and the override string. Further rows give the Git HEAD
at configure time, replay command, initial membership and workload.
Reconfigure after changing revisions. The revision identifies the base
when building uncommitted changes. The fixture was generated with the
ER-03B working changes on 88304d54c7ebde8ecf5a61d9ff38144861df52ef.
Stored draws drive playback. Scheduler rows identify pending events by
scheduled minus executed IDs. Send IDs link message bodies to planned
faults and deliveries. Timer arms, client order and outcomes, final
replica images and stop signature are checked too. Playback checks all
rows and rejects missing or trailing decisions. It preserves the
recorded source label to allow cross-revision regression checks.

The fixture injects a second observed leader in term one after a duplicate
send. The minimizer deletes explicit send overrides one at a time, keeping
only changes that reproduce the same stop signature. It reduces ndx to d.
It does not minimize arbitrary generated draws or promise a global minimum.
The fixture fails at event eight and replays twice. Disabling the injection
restores completion. Other controls alter a GET result, omit a certified
prefix in both observation orders, tamper with replay and exhaust budgets.
