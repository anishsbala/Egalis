# Fixed membership safety model

Reference [extended Raft](https://raft.github.io/raft.pdf), Figure 2 and
§§5–8, SHA-256 5a5c679b6a7c88007faeff8c3eef19a77e9e5caa8bd7390922584fe8ecf0ce1f.
Design reference [raft.tla](https://github.com/ongardie/raft.tla/blob/6ecbdbcf1bcde2910367cdfd67f31b0bae447ddd/raft.tla),
copyright 2014 Diego Ongaro, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
Egalis.tla is a new bounded formulation. The differences below describe
the translation. No production code is derived from the reference.

## Run from repository root

Use Python 3.10+ and JDK 22. Download [TLC v1.8.0](https://github.com/tlaplus/tlaplus/releases/tag/v1.8.0).

    gh release download v1.8.0 --repo tlaplus/tlaplus --pattern tla2tools.jar --dir build/tlc-209da27
    python model/check.py --toolchain 209da27

The v1.8.0 asset changed on 2026-12-31. CI uses upstream commit
209da27a13060a651238403573b68ee32f2cd952, release asset 975008454,
SHA-256 649f217632db06cd5ae2f6e4fc82a0ea0872e6471f7b6b59fe19a3e02db5abdf.
The [upstream diff](https://github.com/tlaplus/tlaplus/compare/52a6ba2d8259ab43c365cc525d4f36e4da2986c9...209da27a13060a651238403573b68ee32f2cd952)
affects PlusCal. Comparing the two archives found changes to the manifest,
Validator and trans classes and one new nested PlusCal class. All TLC class
contents matched. Do not accept a future replacement by tag alone.

Historical runs with the retained original build/tla2tools.jar still use
`python model/check.py` and the original 52a6ba2 pin. Each selector admits
exactly one digest. The new logs live under build/tlc-209da27/logs.

The runner checks SHA-256 before execution, uses isolated copies, two workers,
768 MiB heap, fingerprint polynomial 0, and a 300 second timeout per run.
Historical logs go to build/tlc. Any unexpected exit, missing named witness, timeout or
incomplete clean search fails the runner. Deadlock checks stay enabled.
Generated counts and times may vary with worker scheduling.

## Abstraction and bounds

All nodes start empty. Three permits any of three voters to campaign in
term 1. Five permits voters 1 and 2 to campaign among five in term 1.
Both disable proposals. Repair starts just after unanimous term 1 election
of voter 1 among three. Only voter 2 can campaign for term 2. Up to two
entries per log, each identified by origin term, leader and index. Every
proposal extends the log. The value stands for a unique command.

Compared with Ongaro's Restart, Timeout and RPC handlers, omit restarts,
combine self-vote with timeout and make RequestVote and its reply atomic.
Absent RPCs can be lost. AppendEntries can send the full remaining suffix
from any previous position. Save retains one immutable request alongside
arbitrarily many immediate deliveries. Receive can replay it repeatedly,
Drop removes it. Lower-term requests are ignored (no log change), and
higher-term responses and per-peer probe bookkeeping are abstracted away.
Decide uses current copies directly in place of match acknowledgments.
This does not cover delayed success after a follower overwrites a suffix,
or arbitrary queues and reordered election replies. Test those separately.
Follower commit takes the maximum with the old value to avoid regression
under short delayed appends. Apply records ordered commands separately.

Safety only. No fairness in these finite runs. Progress needs a reachable
majority, durable completion, fair timers and delivery, eventual stability
and enough time between elections. No proof of unbounded safety, liveness,
disk behavior or implementation correctness follows.

## Figure 2 refinement plan

See the [ER-02 handler and test mapping](../docs/raft-core.md) for implementation status.

| State and action | Required handler and regression |
|---|---|
| term, vote, log | Persist changes before dependent effects. Serialize input, reject stale completion and stop on storage failure. |
| role, Timeout, grants, Win | Election timer generation, randomized retry and self vote, distinct current-term member grants. Exercise split vote, stale timer, duplicate reply and 2/3 vs 3/5. |
| Vote, Fresh | RequestVote compares last term then index. Reset timeout on grant or valid leader contact. Reject second choice. Test fresher short log and stale candidate. |
| All RPCs | Observe higher term before filtering outdated probes from valid peers. Demote and clear vote on term increase. Reject stale requests with current term. Test delayed rejection and equal-term leader contact. |
| RPC, Receive | AppendEntries validates previous index and term. Truncate only at first conflict beyond commit. Heartbeat must retain extra suffix. Bound follower commit by last matching index. Test reconnect and shorter replay. |
| Leader progress (abstract) | Start next at tail + 1 and remote match at zero. Advance monotonically on correlated success, back off only live probes above match. Test old failure after newer success. |
| Decide, cert, commit | Require majority at current-term index. Test prior-term copies alone cannot commit, then current entry commits both. Minority stalls. |
| Apply, applied | Apply in order once through commit. No early success. Test stepdown during pending request and compare histories at shared indices. |

ElectionSafety checks historical winners. LogMatching compares prefixes at
equal index and term. LeaderCompleteness compares each decision certificate
to all later-term election snapshots even if the decision was observed late.
The decision term governs that comparison, including indirectly committed
entries. Committed requires certificate support. Monotone checks commit and
prefix preservation on every transition. ApplicationSafety compares executed
prefixes and local log agreement through the applied index.

## Recorded run on Windows, Java 22.0.2

| Case | Exit | Generated | Distinct | Depth | Seconds |
|---|---:|---:|---:|---:|---:|
| three | 0 | 478 | 104 | 7 | 1 |
| five | 0 | 4261 | 590 | 9 | 1 |
| repair | 0 | 1638795 | 189330 | 21 | 16 |

All three queues drained. Expected counterexamples use exit 12. In the
mutant only, replace the vote ownership check with TRUE. Minimal six-action
trace from the empty state follows. Nodes 1 and 2 self-vote. Node 1 grants
2 a vote and 2 wins. Node 2 grants 1 a vote and 1 wins. ElectionSafety fails
in term 1. A different interleaving can produce the same violation.
The clean model also violates two deliberately negated reachability probes
in isolated runs. NoIndirect witnesses application of terms 1 then 2 without
a term 1 decision. NoRepair witnesses a retained term 1 append destined
for a node with a term 2 first entry. It does not require actual truncation.
Neither probe is a safety requirement.
