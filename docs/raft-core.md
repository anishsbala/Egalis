# ER-02 single-group core

This records the original in-memory gate. Current owners must also persist
commit and snapshot state and restore before application as described in
[recovery](raft-recovery.md) and [client integration](raft-client.md).

[Interface](../include/egalis/raft/core.hpp), [handlers](../src/raft/core.cpp),
[direct schedules](../tests/unit/raft_test.cpp) and [bounded model](../model/README.md).
Build the egalis_raft_tests target and run CTest with -R '^Raft\.' using
the [local configuration](er.md). The shared egalis_kv target contains
the existing command implementation. Legacy protocol and scheduler code
remain outside the core.

## Runner contract

One owner serializes Core::step for a fixed group and local voter. All
voters must use the same configuration. The constructor sorts three or
five unique positive IDs. Term and index zero denote initial state and
the empty prefix. Term, timer, probe and index advancement cannot wrap.
Vector capacity bounds the log. Traffic is trusted, non-Byzantine and
may be lost, duplicated, delayed or reordered. This layer has no codec.

Deliver Start once. Each returned arm replaces the preceding deadline,
including across role changes. Queue its Timer after delay logical ticks.
Return the original generation even if cancellation races delivery.
The leader period is 2 ticks. Each election arm draws 10 through 19
ticks using the injected unsigned jitter modulo 10. The runner supplies
independent random draws or recorded values. A vote grant or non-stale
leader contact resets the election deadline, including a prefix mismatch.
A higher term alone preserves an existing election timer. A demoted
leader needs a fresh one. Self votes and local copies count directly.
Never deliver a message recursively.

The injected Persist callback must synchronously save the entire
(group, voter, term, vote, log) image before returning true. Copy it
if retaining it. No completion event exists to reorder. False suppresses
all effects and permanently stops the node. Exceptions from callbacks
stop it and propagate. Discard a failed core, including any speculative
in-memory state. Tests only copy images into memory. There is no disk
durability, restart, snapshot or compaction at this gate.

Consume the entire successful batch before another input. Replace the
timer, consume Apply records in order, then enqueue outgoing traffic.
applied() is the last index handed off under this synchronous contract.
Application failure must halt the owner. Apply carries the command and
group-scoped client and sequence identity. The core emits no client
success. Nonleaders ignore proposals. ER-03 must execute the KV operation,
deduplicate retries and return results only after application.

## Figure 2 and model mapping

| Model obligation | Handler and constraint | Raft tests |
| --- | --- | --- |
| Persistent term, vote and log | step gates all dependent effects on Persist and rejects reentry | StorageFailureSuppressesVotesAndAppend, PersistenceCannotReenterAndExceptionsStopCore |
| Timeout, Win, ElectionSafety | handle(Timer) campaigns once per generation. receive(VoteReply) counts distinct current-term voters | CheckedConfiguration, SplitVoteAndGeneration, DelayedGrantCannotElectInNextTerm, FiveDistinctVotersAndIdentityFences |
| Vote, Fresh, LeaderCompleteness | receive(Vote) checks term then index and prior choice. handle(Envelope) checks identity and observes higher terms before correlation | FreshnessVoteAndTimerPolicy, PriorTermNeedsCurrentTermAndProbeCorrelation |
| Receive, LogMatching, Monotone | merge requires a matching prefix and replaces only conflicting uncommitted entries. Short replay preserves suffix and bounds commit | SuffixRepairAndShortReplay, FiveHealAfterReplacementAndLateSuccess |
| Delayed replies beyond model | replicate retries one frozen range per peer, advertising latest commit. receive(AppendReply) consumes its token once per term and peer. Only failures above match can back off | RoundTripLongerThanHeartbeat, PriorTermNeedsCurrentTermAndProbeCorrelation |
| Decide, Committed | decide takes median including the local copy and checks current term before advancing | PriorTermNeedsCurrentTermAndProbeCorrelation, FiveDistinctVotersAndIdentityFences |
| Apply, ApplicationSafety | step emits every newly committed index in order. Peer::run checks committed prefix preservation and ordered Apply effects. Healing compares applied entries across all five voters | SuffixRepairAndShortReplay, FiveHealAfterReplacementAndLateSuccess |

Progress assumes a stable connected majority, fair timers and delivery,
completing persistence, and sufficiently timely leader contact after
stabilization. A new leader needs a current-term proposal to commit older
entries indirectly. The direct schedules are finite examples. They do
not prove the implementation or check every possible history.

## Negative control

In an isolated working copy, remove the condition on the block beginning
with if (!peer.through) in replicate, leaving its body unconditional.
Rebuild and run Raft.RoundTripLongerThanHeartbeat. Replacing the token
on each send invalidates the first delayed success, so the expected
follow-up append is missing. Restore the condition and rerun all tests.
